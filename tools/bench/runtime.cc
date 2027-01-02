// Run-time benchmark.
//
// For every workload it prints one line per operation:
//   workload  operation  ns/op  instructions/op  bytes  fnv(bytes)
//
// - ns/op is the best of --runs runs (noisy, informational only).
// - instructions/op is counted with perf_event_open in user space (Linux).
//   It is stable enough to gate on. It is -1 when the counter is not
//   available, as in most virtual machines: count_instructions.py counts with
//   callgrind instead.
// - bytes and fnv identify the output. Every backend must print the same
//   values, so this also checks wire compatibility.
//
// "load" reads a new copy of the buffer each time. Some data load in a few
// nanoseconds, whatever their size: for them, it is the average of many loads
// of one copy.
//
// "save" writes to a buffer that is used again, so it has enough memory. The
// workloads "...-new-buffer" start with an empty one, "...-file" write a file
// and "...-mmap" a mapped file.
//
// Build: target cista-bench-runtime (CMake), once per backend.
// Usage: cista-bench-runtime [--runs N] [--scale S] [--filter substring]

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <algorithm>
#include <functional>
#include <limits>
#include <memory>
#include <string>
#include <type_traits>
#include <vector>

#include "cista/containers/rtree.h"
#include "cista/mmap.h"
#include "cista/serialization.h"

#include "counter.h"

namespace bench {

namespace data = cista::offset;

std::uint64_t fnv(std::vector<std::uint8_t> const& b) {
  auto h = std::uint64_t{14695981039346656037ULL};
  for (auto const c : b) {
    h = (h ^ c) * 1099511628211ULL;
  }
  return h;
}

// ---- workloads
// ---------------------------------------------------------------

struct pod {
  std::uint64_t a;
  std::uint32_t b, c, d, e;
  std::uint16_t f, g;
  std::uint8_t h, i;
  float j;
};
static_assert(sizeof(pod) == 40U || sizeof(pod) == 32U);

struct inner {
  std::uint32_t x, y;
  double z;
};

// Workload types have no implicit padding (but for "padded"), so that the
// output hash is the same in every build (padding bytes are not deterministic).
template <typename String, typename Tags>
struct basic_rec {
  std::uint64_t id;
  std::uint32_t kind;
  std::uint32_t flags;
  String name;
  Tags tags;
  double score;
  inner pos;
  data::array<inner, 2> box;
};
using rec = basic_rec<data::string, data::vector<std::uint32_t>>;
using raw_rec =
    basic_rec<cista::raw::string, cista::raw::vector<std::uint32_t>>;

struct leaf {
  std::uint64_t a, b;
  std::uint32_t c, d;
};

struct msg {
  std::uint64_t id;
  std::uint32_t seq, flags;
  data::string text;
  inner pos;
};

struct strings_only {
  data::vector<data::string> v;
};

struct deep3 {
  std::uint32_t a;
  std::uint32_t filler;
  data::vector<std::uint16_t> b;
};
struct deep2 {
  deep3 x;
  data::vector<deep3> y;
};
struct deep1 {
  deep2 p;
  data::vector<deep2> q;
};

struct node {
  std::uint64_t id;
  data::vector<data::ptr<node>> out;
};
struct graph {
  data::vector<data::unique_ptr<node>> nodes;
};

// Small vectors inside of a large one.
struct names {
  std::uint64_t id;
  data::vector<data::string> v;
};

struct link {
  std::uint64_t id;
  data::ptr<inner> target;
};
struct links {
  data::vector<data::indexed_vector<inner>> targets;
  data::vector<link> v;
};

// Every element has its own indexed vector and pointers into it and into the
// ones before: new targets and pointers take turns.
struct group {
  data::indexed_vector<inner> targets;
  data::vector<data::ptr<inner>> links;
};

// Much content, and only one pointer to check.
struct large_content {
  data::vector<std::uint64_t> content;
  data::unique_ptr<inner> target;
  data::ptr<inner> link;
};

// The only type with implicit padding, for the mode that clears it.
struct padded {
  std::uint8_t a;
  std::uint32_t b;
  std::uint8_t c;
  std::uint64_t d;
};

using hmap = data::hash_map<std::uint64_t, inner>;
using hsmap = data::hash_map<data::string, std::uint64_t>;

using tree = data::rtree<std::uint64_t>;

// Older versions of Cista save what a deleted or moved entry has left behind.
// Without it, every version writes the same bytes.
void clear_unused_entries(tree& t) {
  auto used = std::vector<std::uint32_t>(t.nodes_.size(), 0U);
  auto todo = std::vector<tree::node_idx_t>{t.m_.root_};
  while (!todo.empty()) {
    auto const idx = todo.back();
    todo.pop_back();
    auto const& n = t.get_node(idx);
    used[cista::to_idx(idx)] = n.count_;
    if (n.kind_ == tree::kind::kBranch) {
      for (auto i = 0U; i != n.count_; ++i) {
        todo.push_back(n.children_[i]);
      }
    }
  }
  auto idx = std::size_t{0U};
  for (auto& n : t.nodes_) {
    for (auto i = std::size_t{used[idx]}; i != n.rects_.size(); ++i) {
      n.rects_[i] = tree::rect{};
      if (n.kind_ == tree::kind::kLeaf) {
        n.data_[i] = 0U;
      } else {
        n.children_[i] = tree::node_idx_t{0U};
      }
    }
    ++idx;
  }
}

using bytes = std::vector<std::uint8_t>;

struct workload {
  std::string name_;
  std::function<void()> build_;  // build input data (not measured)
  std::function<void()> save_;
  std::function<bytes()> saved_;  // what save_ has written (not measured)
  std::function<void(bytes&)> load_;
  bool small_;  // per-call cost: repeat many times

  // Only for data that load in constant time: loads n times.
  std::function<void(bytes&, std::size_t n)> load_repeatedly_{};
};

template <typename T>
std::function<void()> builder(std::shared_ptr<T> const& value,
                              std::function<void(T&)> init) {
  return [value, init]() {
    *value = T{};
    init(*value);
  };
}

// Saves to a buffer that is used again, so it already has enough memory.
template <typename T, cista::mode Mode>
workload make_workload(std::string name, std::function<void(T&)> init,
                       bool const small) {
  auto value = std::make_shared<T>();
  auto out = std::make_shared<cista::buf<bytes>>();
  return workload{std::move(name),
                  builder(value, init),
                  [value, out]() {
                    out->reset();
                    cista::serialize<Mode>(*out, *value);
                  },
                  [out]() { return out->buf_; },
                  [](bytes& b) {
                    auto const* const p = cista::deserialize<T, Mode>(b);
                    do_not_optimize(p);
                  },
                  small};
}

// For plain data, which load in constant time. The time of a single load would
// mostly show if the start of the buffer is still in the cache. Loading does
// not change these buffers, so it can be repeated.
template <typename T, cista::mode Mode>
workload make_constant_load_workload(std::string name,
                                     std::function<void(T&)> init) {
  auto w = make_workload<T, Mode>(std::move(name), std::move(init), false);
  w.load_repeatedly_ = [](bytes& b, std::size_t const n) {
    for (auto i = std::size_t{0U}; i != n; ++i) {
      auto const* const p = cista::deserialize<T, Mode>(b);
      do_not_optimize(p);
    }
  };
  return w;
}

// The other targets. Loading is not measured: it does not depend on the target.
template <typename T, cista::mode Mode>
workload make_new_buffer_workload(std::string name,
                                  std::function<void(T&)> init,
                                  bool const small) {
  auto value = std::make_shared<T>();
  auto out = std::make_shared<bytes>();
  return workload{std::move(name),
                  builder(value, init),
                  [value, out]() {
                    *out = bytes{};  // frees the memory
                    *out = cista::serialize<Mode>(*value);
                  },
                  [out]() { return *out; },
                  {},
                  small};
}

template <typename T, cista::mode Mode>
workload make_file_workload(std::string name, std::function<void(T&)> init) {
  constexpr auto const path = "cista-bench-runtime.bin";
  auto value = std::make_shared<T>();
  return workload{std::move(name),
                  builder(value, init),
                  [value]() {
                    auto f = cista::file{path, "w+"};
                    cista::serialize<Mode>(f, *value);
                  },
                  []() {
                    auto const b = cista::file{path, "r"}.content();
                    std::remove(path);
                    return bytes(b.begin(), b.end());
                  },
                  {},
                  false};
}

// Includes the destructor, which gives the file its final size.
template <typename T, cista::mode Mode>
workload make_mmap_workload(std::string name, std::function<void(T&)> init) {
  constexpr auto const path = "cista-bench-runtime-mmap.bin";
  auto value = std::make_shared<T>();
  return workload{std::move(name),
                  builder(value, init),
                  [value]() {
                    auto m = cista::buf<cista::mmap>{cista::mmap{path}};
                    cista::serialize<Mode>(m, *value);
                  },
                  []() {
                    auto const b = cista::file{path, "r"}.content();
                    std::remove(path);
                    return bytes(b.begin(), b.end());
                  },
                  {},
                  false};
}

template <typename Mode, typename = void>
struct has_zero_padding : std::false_type {};
template <typename Mode>
struct has_zero_padding<Mode, std::void_t<decltype(Mode::ZERO_PADDING)>>
    : std::true_type {};

// Older versions of Cista do not have this mode: nothing to compare with.
template <typename Mode>
void add_zero_padding_workload(std::vector<workload>& w,
                               std::size_t const scale) {
  if constexpr (has_zero_padding<Mode>::value) {
    w.push_back(
        make_constant_load_workload<data::vector<padded>, Mode::ZERO_PADDING>(
            "padded-zero-padding", [scale](data::vector<padded>& v) {
              v.resize(static_cast<std::uint32_t>(1'000'000U * scale / 10U));
              auto i = std::uint32_t{0U};
              for (auto& p : v) {
                std::memset(static_cast<void*>(&p), 0xFF, sizeof(p));
                p.a = 1U;
                p.b = i;
                p.c = 2U;
                p.d = i * 7ULL;
                ++i;
              }
            }));
  }
}

// The same order on every machine.
template <typename T>
void shuffle(T& v) {
  auto x = std::uint64_t{42U};
  for (auto n = v.size(); n > 1U; --n) {
    x = x * 6364136223846793005ULL + 1442695040888963407ULL;
    auto const i = static_cast<std::uint32_t>((x >> 33U) % n);
    std::swap(v[n - 1U], v[i]);
  }
}

std::vector<workload> workloads(std::size_t const scale) {
  using cista::mode;
  auto w = std::vector<workload>{};

  auto const pods = [scale](data::vector<pod>& v) {
    v.resize(static_cast<std::uint32_t>(2'000'000U * scale / 10U));
    auto i = std::uint32_t{0U};
    for (auto& p : v) {
      std::memset(&p, 0, sizeof(p));
      p.a = i * 7ULL;
      p.b = i;
      p.c = i ^ 0x55U;
      p.d = i * 3U;
      p.e = 1U;
      p.f = static_cast<std::uint16_t>(i);
      p.g = 2U;
      p.h = static_cast<std::uint8_t>(i);
      p.i = 3U;
      p.j = static_cast<float>(i) * 0.5F;
      ++i;
    }
  };
  w.push_back(
      make_constant_load_workload<data::vector<pod>, mode::NONE>("pods", pods));
  w.push_back(make_workload<data::vector<pod>, mode::SERIALIZE_BIG_ENDIAN>(
      "pods-big-endian", pods, false));

  auto const add_recs = [](auto& v, std::size_t const n) {
    for (auto i = 0U; i != n; ++i) {
      auto& r = v.emplace_back();
      r.id = i;
      r.kind = i % 7U;
      r.name = i % 2U == 0U ? "short" : "a record name that is too long";
      for (auto j = 0U; j != 8U; ++j) {
        r.tags.push_back(i + j);
      }
      r.score = i * 0.25;
      r.pos = inner{i, i + 1U, 1.5};
      r.box[0] = inner{1U, 2U, 3.0};
      r.box[1] = inner{4U, 5U, 6.0};
    }
  };
  auto const recs = [=](data::vector<rec>& v) {
    add_recs(v, 300'000U * scale / 10U);
  };
  w.push_back(
      make_workload<data::vector<rec>, mode::NONE>("recs", recs, false));
  w.push_back(make_new_buffer_workload<data::vector<rec>, mode::NONE>(
      "recs-new-buffer", recs, false));
  w.push_back(make_file_workload<data::vector<rec>, mode::NONE>(
      "recs-file",
      [=](data::vector<rec>& v) { add_recs(v, 30'000U * scale / 10U); }));
  w.push_back(make_mmap_workload<data::vector<rec>, mode::NONE>(
      "recs-mmap",
      [=](data::vector<rec>& v) { add_recs(v, 30'000U * scale / 10U); }));
  w.push_back(make_workload<cista::raw::vector<raw_rec>, mode::NONE>(
      "recs-raw",
      [=](cista::raw::vector<raw_rec>& v) {
        add_recs(v, 300'000U * scale / 10U);
      },
      false));

  auto const forest = [scale](data::vector<data::unique_ptr<leaf>>& v) {
    auto const n = 500'000U * scale / 10U;
    for (auto i = 0U; i != n; ++i) {
      v.emplace_back(data::make_unique<leaf>(leaf{i, i * 2ULL, i, 7U}));
    }
  };
  w.push_back(make_workload<data::vector<data::unique_ptr<leaf>>, mode::NONE>(
      "forest", forest, false));
  w.push_back(
      make_workload<data::vector<data::unique_ptr<leaf>>, mode::DEEP_CHECK>(
          "forest-deep-check", forest, false));

  auto const m = [](msg& x) {
    x.id = 1234567U;
    x.seq = 42U;
    x.flags = 3U;
    x.text = "thirty characters long message";
    x.pos = inner{7U, 8U, 9.5};
  };
  w.push_back(make_workload<msg, mode::NONE>("msg", m, true));
  w.push_back(
      make_new_buffer_workload<msg, mode::NONE>("msg-new-buffer", m, true));
  w.push_back(make_workload<msg, mode::WITH_VERSION>("msg-version", m, true));
  w.push_back(make_workload<msg, mode::WITH_VERSION | mode::WITH_INTEGRITY>(
      "msg-version-integrity", m, true));
  w.push_back(make_workload<msg, mode::WITH_STATIC_VERSION>(
      "msg-static-version", m, true));

  auto const strs = [scale](strings_only& s) {
    auto const n = 300'000U * scale / 10U;
    for (auto i = 0U; i != n; ++i) {
      s.v.emplace_back(i % 3U == 0U ? "abc" : "a string that does not fit SSO");
    }
  };
  w.push_back(make_workload<strings_only, mode::NONE>("strings", strs, false));
  // The characters of neighboring strings are at random places in memory.
  w.push_back(make_workload<strings_only, mode::NONE>(
      "strings-shuffled",
      [=](strings_only& s) {
        strs(s);
        shuffle(s.v);
      },
      false));

  // The characters are at random places in memory, but the vectors of strings
  // are in order.
  auto const nested = [scale](data::vector<names>& v) {
    auto const n = 60'000U * scale / 10U;
    auto s = std::vector<data::string>{};
    for (auto i = 0U; i != 4U * n; ++i) {
      s.emplace_back("a string that does not fit SSO");
    }
    shuffle(s);
    for (auto i = 0U; i != n; ++i) {
      auto& x = v.emplace_back();
      x.id = i;
      x.v.reserve(4U);
      for (auto j = 0U; j != 4U; ++j) {
        x.v.emplace_back(std::move(s[4U * i + j]));
      }
    }
  };
  w.push_back(make_workload<data::vector<names>, mode::NONE>("nested-strings",
                                                             nested, false));
  // The vectors are at random places, too.
  w.push_back(make_workload<data::vector<names>, mode::NONE>(
      "nested-strings-shuffled",
      [=](data::vector<names>& v) {
        nested(v);
        shuffle(v);
      },
      false));

  auto const deep = [scale](deep1& d) {
    auto const n = 20'000U * scale / 10U;
    for (auto i = 0U; i != n; ++i) {
      auto& d2 = d.q.emplace_back();
      d2.x.a = i;
      d2.x.b.push_back(1U);
      for (auto j = 0U; j != 4U; ++j) {
        auto& d3 = d2.y.emplace_back();
        d3.a = j;
        d3.b.push_back(static_cast<std::uint16_t>(j));
        d3.b.push_back(static_cast<std::uint16_t>(i));
      }
    }
  };
  w.push_back(make_workload<deep1, mode::NONE>("deep-nesting", deep, false));

  auto const gr = [scale](graph& g) {
    auto const n = 100'000U * scale / 10U;
    for (auto i = 0U; i != n; ++i) {
      auto& nd = g.nodes.emplace_back(data::make_unique<node>());
      nd->id = i;
    }
    for (auto i = 0U; i != n; ++i) {
      g.nodes[i]->out.push_back(g.nodes[(i * 7U + 1U) % n].get());
      g.nodes[i]->out.push_back(g.nodes[(i * 13U + 5U) % n].get());
    }
  };
  w.push_back(make_workload<graph, mode::NONE>("raw-pointers", gr, false));

  // Layers, with edges to random nodes of the layer before: no path has more
  // than 16 nodes, because older versions of Cista follow pointers recursively.
  auto const layers = [scale](graph& g) {
    auto const size = 6'250U * scale / 10U;
    for (auto i = 0U; i != 16U * size; ++i) {
      auto& nd = g.nodes.emplace_back(data::make_unique<node>());
      nd->id = i;
    }
    for (auto i = 0U; i != 16U * size; ++i) {
      auto const first = i < size ? 0U : (i / size - 1U) * size;
      auto const target = [&](std::size_t const x) {
        return i < size ? i : first + x % size;
      };
      g.nodes[i]->out.push_back(g.nodes[target(i * 7U + 1U)].get());
      g.nodes[i]->out.push_back(g.nodes[target(i * 13U + 5U)].get());
    }
  };
  w.push_back(make_workload<graph, mode::DEEP_CHECK>("raw-pointers-deep-check",
                                                     layers, false));

  auto const large = [scale](large_content& l) {
    l.content.resize(static_cast<std::uint32_t>(4'000'000U * scale / 10U));
    auto i = std::uint64_t{0U};
    for (auto& x : l.content) {
      x = ++i;
    }
    l.target = data::make_unique<inner>();
    l.link = l.target.get();
  };
  w.push_back(make_constant_load_workload<large_content, mode::DEEP_CHECK>(
      "one-pointer-deep-check", large));

  auto const lnk = [scale](links& l) {
    auto const n = 30'000U * scale / 10U;
    for (auto i = 0U; i != n; ++i) {
      l.targets.emplace_back().resize(10U);
    }
    for (auto i = 0U; i != 10U * n; ++i) {
      auto const k = (i * 7919ULL) % (10U * n);
      l.v.push_back(link{i, &l.targets[k / 10U][k % 10U]});
    }
  };
  w.push_back(make_workload<links, mode::NONE>("indexed-vectors", lnk, false));

  auto const groups = [scale](data::vector<group>& v) {
    v.resize(static_cast<std::uint32_t>(30'000U * scale / 10U));
    for (auto i = std::uint64_t{0U}; i != v.size(); ++i) {
      v[i].targets.resize(10U);
      for (auto k = std::uint64_t{0U}; k != 10U; ++k) {
        auto const from = k % 2U == 0U ? i : (i * 7919U + k) % (i + 1U);
        v[i].links.push_back(&v[from].targets[k]);
      }
    }
  };
  w.push_back(make_workload<data::vector<group>, mode::NONE>(
      "indexed-vectors-in-turns", groups, false));

  auto const hm = [scale](hmap& h) {
    auto const n = 200'000U * scale / 10U;
    for (auto i = 0U; i != n; ++i) {
      h.emplace(i * 2654435761ULL, inner{i, i + 1U, 0.5});
    }
  };
  w.push_back(make_workload<hmap, mode::NONE>("hash-map", hm, false));

  auto const hsm = [scale](hsmap& h) {
    auto const n = 100'000U * scale / 10U;
    for (auto i = 0U; i != n; ++i) {
      h.emplace(data::string{"key-number-" + std::to_string(i)}, i);
    }
  };
  w.push_back(make_workload<hsmap, mode::NONE>("hash-map-strings", hsm, false));

  auto const indexed_pods = [scale](data::vector<cista::indexed<pod>>& v) {
    v.resize(static_cast<std::uint32_t>(500'000U * scale / 10U));
    auto i = std::uint32_t{0U};
    for (auto& p : v) {
      std::memset(static_cast<void*>(&p), 0, sizeof(p));
      p.a = i++;
    }
  };
  w.push_back(
      make_constant_load_workload<data::vector<cista::indexed<pod>>,
                                  mode::NONE>("indexed-pods", indexed_pods));

  auto const ints = [scale](data::vector<std::uint32_t>& v) {
    v.resize(static_cast<std::uint32_t>(5'000'000U * scale / 10U));
    auto i = std::uint32_t{0U};
    for (auto& x : v) {
      x = ++i;
    }
  };
  w.push_back(
      make_workload<data::vector<std::uint32_t>, mode::SERIALIZE_BIG_ENDIAN>(
          "ints-big-endian", ints, false));

  auto const bools = [scale](data::vector<bool>& v) {
    v.resize(static_cast<std::uint32_t>(4'000'000U * scale / 10U));
    auto i = std::uint32_t{0U};
    for (auto& x : v) {
      x = i++ % 3U == 0U;
    }
  };
  w.push_back(
      make_workload<data::vector<bool>, mode::NONE>("bools", bools, false));

  add_zero_padding_workload<mode>(w, scale);

  auto const wide = [scale](data::vector<data::u16string>& v) {
    for (auto i = 0U; i != 100'000U * scale / 10U; ++i) {
      v.emplace_back(u"a wide string of about forty characters.");
    }
  };
  w.push_back(make_workload<data::vector<data::u16string>, mode::NONE>(
      "wide-strings", wide, false));

  // A third of the entries is deleted again.
  auto const entries = [scale](std::uint32_t const full_size) {
    return [scale, full_size](tree& t) {
      auto const n = static_cast<std::uint32_t>(full_size * scale / 10U);
      auto const corner = [](std::uint32_t const i) {
        auto const x = i * 2654435761U;
        return tree::coord_t{static_cast<float>(x >> 20U),
                             static_cast<float>((x >> 8U) & 0xFFFU)};
      };
      for (auto i = 0U; i != n; ++i) {
        t.insert(corner(i), corner(i), std::uint64_t{i});
      }
      for (auto i = 0U; i < n; i += 3U) {
        t.delete_element(corner(i), corner(i), std::uint64_t{i});
      }
      clear_unused_entries(t);
    };
  };
  w.push_back(
      make_workload<tree, mode::NONE>("rtree", entries(500'000U), false));
  w.push_back(
      make_file_workload<tree, mode::NONE>("rtree-file", entries(50'000U)));

  return w;
}

}  // namespace bench

int main(int argc, char** argv) {
  auto runs = 3U;
  auto scale = std::size_t{10U};
  auto filter = std::string{};
  for (auto i = 1; i < argc; ++i) {
    auto const arg = std::string{argv[i]};
    if (arg == "--runs" && i + 1 < argc) {
      runs = static_cast<unsigned>(std::stoul(argv[++i]));
    } else if (arg == "--scale" && i + 1 < argc) {
      scale = std::stoul(argv[++i]);
    } else if (arg == "--filter" && i + 1 < argc) {
      filter = argv[++i];
    } else {
      std::fprintf(stderr,
                   "usage: %s [--runs N] [--scale S (10 = full)] "
                   "[--filter substring]\n",
                   argv[0]);
      return 1;
    }
  }

  auto counter = bench::instr_counter{};
#if defined(CISTA_BACKEND)
  std::printf("# backend: %s\n",
              CISTA_BACKEND == CISTA_BACKEND_REFLECTION ? "reflection"
              : CISTA_BACKEND == CISTA_BACKEND_PACKS    ? "packs"
                                                        : "legacy");
#else
  std::printf("# backend: legacy (pre-backend.h)\n");
#endif
  if (!counter.ok()) {
    std::printf("# instruction counter not available\n");
  }
  std::printf("# workload operation ns/op instructions/op bytes fnv\n");

  for (auto& w : bench::workloads(scale)) {
    if (!filter.empty() && w.name_.find(filter) == std::string::npos) {
      continue;
    }
#if defined(M_PERTURB)
    // Zero every allocation while the input is built, so that padding bytes
    // and with them the output hash are the same in every build.
    mallopt(M_PERTURB, 0xFF);
#endif
    w.build_();
#if defined(M_PERTURB)
    mallopt(M_PERTURB, 0);
#endif
    auto const reps = w.small_ ? 100'000U : 1U;

    // Save. The first time does not count: a buffer that is used again gets its
    // memory.
    w.save_();
    auto best_save = std::numeric_limits<double>::max();
    auto save_instr = -1LL;
    for (auto r = 0U; r != runs; ++r) {
      counter.start();
      auto const t0 = std::chrono::steady_clock::now();
      for (auto k = 0U; k != reps; ++k) {
        w.save_();
      }
      auto const t1 = std::chrono::steady_clock::now();
      auto const instr = counter.stop();
      best_save = std::min(
          best_save,
          std::chrono::duration<double, std::nano>(t1 - t0).count() / reps);
      save_instr = instr < 0 ? -1 : instr / static_cast<long long>(reps);
    }
    counter.dump(w.name_, "save", std::size_t{runs} * reps);

    auto const out = w.saved_();
    std::printf("%s save %.2f %lld %zu %016llx\n", w.name_.c_str(), best_save,
                save_instr, out.size(),
                static_cast<unsigned long long>(bench::fnv(out)));
    std::fflush(stdout);
    if (!w.load_) {
      continue;
    }

    // Load: every run deserializes a fresh copy (loading converts in place).
    auto best_load = std::numeric_limits<double>::max();
    auto load_instr = -1LL;
    auto n_loads = std::size_t{0U};
    auto copies = std::vector<bench::bytes>(reps == 1U ? 1U : 64U, out);
    for (auto r = 0U; r != runs; ++r) {
      for (auto& c : copies) {
        c = out;
      }
      if (w.load_repeatedly_) {
        auto const time_loads = [&](std::size_t const n) {
          auto const t0 = std::chrono::steady_clock::now();
          w.load_repeatedly_(copies[0U], n);
          auto const t1 = std::chrono::steady_clock::now();
          return std::chrono::duration<double, std::nano>(t1 - t0).count();
        };

        // At least 1,024 loads: with a few, the clock and the counter would
        // count as well. Old versions of Cista need more than 1 ms for one
        // load, so one is enough there. The best of four decides, because with
        // valgrind, the first load can take 1 ms in every version.
        auto ns = time_loads(1U);
        for (auto i = 0U; i != 3U; ++i) {
          ns = std::min(ns, time_loads(1U));
        }
        auto n = std::size_t{ns < 1e6 ? 1'024U : 1U};

        // Twice as many each time, until they take 1 ms.
        for (ns = 0.0; ns < 1e6; n *= 2U) {
          counter.start();
          ns = time_loads(n);
          auto const instr = counter.stop();
          n_loads += n;
          if (ns >= 1e6) {
            best_load = std::min(best_load, ns / static_cast<double>(n));
            load_instr = instr < 0 ? -1 : instr / static_cast<long long>(n);
          }
        }
        continue;
      }
      n_loads += reps;
      auto elapsed = 0.0;
      auto instr_sum = 0LL;
      for (auto k = 0U; k != reps; ++k) {
        auto& c = copies[k % copies.size()];
        if (reps != 1U && k % copies.size() == 0U && k != 0U) {
          for (auto& cc : copies) {
            cc = out;
          }
        }
        counter.start();
        auto const t0 = std::chrono::steady_clock::now();
        w.load_(c);
        auto const t1 = std::chrono::steady_clock::now();
        auto const instr = counter.stop();
        instr_sum = instr < 0 || instr_sum < 0 ? -1 : instr_sum + instr;
        elapsed += std::chrono::duration<double, std::nano>(t1 - t0).count();
      }
      best_load = std::min(best_load, elapsed / reps);
      load_instr =
          instr_sum < 0 ? -1 : instr_sum / static_cast<long long>(reps);
    }
    counter.dump(w.name_, "load", n_loads);

    std::printf("%s load %.2f %lld %zu %016llx\n", w.name_.c_str(), best_load,
                load_instr, out.size(),
                static_cast<unsigned long long>(bench::fnv(out)));
    std::fflush(stdout);
  }
}
