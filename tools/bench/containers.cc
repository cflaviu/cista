// Run-time benchmark of the containers in memory: no saving, no loading.
//
// Prints the same columns as runtime.cc, so compare.py can check the output:
//   container  operation  ns/run  instructions/run  n  result
//
// - ns/run is the best of --runs runs (noisy, informational only).
// - instructions/run is counted as in runtime.cc.
// - n is the number of elements or operations of one run: ns/run divided by n
//   is the time for one of them.
// - result is a checksum of what the operation has returned or left behind. It
//   does not depend on the order or the capacity of a hash table. Every build
//   must print the same.
//
// Build: target cista-bench-containers (CMake), once per backend.
// Usage: cista-bench-containers [--runs N] [--filter substring]

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <algorithm>
#include <functional>
#include <limits>
#include <memory>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "cista/containers/bitset.h"
#include "cista/containers/bitvec.h"
#include "cista/containers/hash_map.h"
#include "cista/containers/rtree.h"
#include "cista/containers/string.h"
#include "cista/containers/vector.h"
#include "cista/equal_to.h"
#include "cista/hashing.h"

#include "counter.h"

namespace bench {

namespace data = cista::offset;

struct benchmark {
  std::string container_, operation_;
  std::size_t n_;
  std::function<void()> prepare_;  // before every run (not measured)
  std::function<void()> run_;
  std::function<std::uint64_t()> result_;  // after the last run (not measured)
};

// The same numbers on every machine.
struct random_numbers {
  std::uint32_t operator()(std::uint32_t const n) {
    x_ = x_ * 6364136223846793005ULL + 1442695040888963407ULL;
    return static_cast<std::uint32_t>((x_ >> 33U) % n);
  }
  std::uint64_t x_{42U};
};

// Without these two, it depends on what ran before if a large block is a part
// of the heap, or new memory from the system with page faults.
void reuse_memory() {
#if defined(__GLIBC__)
  mallopt(M_MMAP_THRESHOLD, 32 * 1024 * 1024);
  mallopt(M_TRIM_THRESHOLD, std::numeric_limits<int>::max());
#endif
}

void use_new_memory() {
#if defined(__GLIBC__)
  mallopt(M_MMAP_THRESHOLD, 128 * 1024);
  malloc_trim(0U);  // The heap would be used first, whatever the threshold.
#endif
}

// ---- hash tables
// -------------------------------------------------------------

struct entry {
  std::uint32_t x, y;
  double z;
};

std::uint64_t key(std::uint64_t const i) { return i * 2654435761ULL; }

// Older versions, and Cista++, have no reserve().
template <typename Map, typename = void>
struct has_reserve : std::false_type {};
template <typename Map>
struct has_reserve<Map, std::void_t<decltype(std::declval<Map&>().reserve(1U))>>
    : std::true_type {};

template <typename Map>
void reserve(Map& m, std::uint32_t const n, std::uint32_t const capacity) {
  if constexpr (has_reserve<Map>::value) {
    m.reserve(n);
  } else {
    m.resize(capacity);
  }
}

void add_hash_map(std::vector<benchmark>& b) {
  using map = data::hash_map<std::uint64_t, entry>;
  constexpr auto const n = 200'000U;

  auto const fill = [](map& m) {
    for (auto i = 0U; i != n; ++i) {
      m.emplace(key(i), entry{i, i + 1U, 0.5});
    }
  };
  auto const checksum = [](map const& m) {
    auto sum = std::uint64_t{m.size()};
    for (auto const& e : m) {
      sum += e.first ^ e.second.x;
    }
    return sum;
  };

  auto const out = std::make_shared<map>();
  auto const clear_out = [=]() { *out = map{}; };
  auto const check_out = [=]() { return checksum(*out); };
  b.push_back(
      {"hash-map", "insert", n, clear_out, [=]() { fill(*out); }, check_out});
  // The same with memory that the system has to provide first.
  b.push_back({"hash-map", "insert-new-memory", n,
               [=]() {
                 *out = map{};
                 use_new_memory();
               },
               [=]() { fill(*out); },
               [=]() {
                 reuse_memory();
                 return checksum(*out);
               }});
  // The number of entries is known: one allocation, no growth.
  b.push_back({"hash-map", "insert-sized", n, clear_out,
               [=]() {
                 reserve(*out, n, 262'143U);
                 fill(*out);
               },
               check_out});

  auto const full = std::make_shared<map>();
  fill(*full);
  b.push_back({"hash-map", "copy", n, clear_out, [=]() { *out = map{*full}; },
               check_out});

  auto const keys = std::make_shared<std::vector<std::uint64_t>>();
  auto random = random_numbers{};
  for (auto i = 0U; i != n; ++i) {
    keys->push_back(key(random(n)));
  }
  auto const sum = std::make_shared<std::uint64_t>();
  b.push_back({"hash-map",
               "find-hit",
               n,
               {},
               [=]() {
                 *sum = 0U;
                 for (auto const k : *keys) {
                   *sum += full->find(k)->second.x;
                 }
               },
               [=]() { return *sum; }});
  b.push_back({"hash-map",
               "find-miss",
               n,
               {},
               [=]() {
                 *sum = 0U;
                 for (auto const k : *keys) {
                   *sum += full->find(k + 1U) == full->end() ? 1U : 0U;
                 }
               },
               [=]() { return *sum; }});

  // Every entry is deleted after n_live others have been added. What is left
  // behind is part of what would be saved.
  auto const check_slots = [=](char const* operation) {
    return [=]() {
      std::printf("# hash-map %s: %llu slots for %llu entries\n", operation,
                  static_cast<unsigned long long>(out->capacity()),
                  static_cast<unsigned long long>(out->size()));
      return checksum(*out);
    };
  };
  auto const add_insert_erase = [&](char const* operation,
                                    std::uint32_t const n_live) {
    constexpr auto const n_inserts = 1'000'000U;
    b.push_back({"hash-map", operation, n_inserts,
                 [=]() {
                   *out = map{};
                   for (auto i = 0U; i != n_live; ++i) {
                     out->emplace(i, entry{i, i + 1U, 0.5});
                   }
                 },
                 [=]() {
                   for (auto i = n_live; i != n_live + n_inserts; ++i) {
                     out->emplace(i, entry{i, i + 1U, 0.5});
                     out->erase(std::uint64_t{i - n_live});
                   }
                 },
                 check_slots(operation)});
  };
  add_insert_erase("insert-erase", 1'000U);
  // The same with a table that does not fit into the L2 cache.
  add_insert_erase("insert-erase-large", 150'000U);

  // All entries are deleted, then others are added, ten times.
  auto const add_refill = [&](char const* operation,
                              std::uint32_t const n_live) {
    constexpr auto const rounds = 10U;
    auto const add = [=](std::uint32_t const from) {
      for (auto i = from; i != from + n_live; ++i) {
        out->emplace(key(i), entry{i, i + 1U, 0.5});
      }
    };
    b.push_back({"hash-map", operation, n_live * rounds,
                 [=]() {
                   *out = map{};
                   add(0U);
                 },
                 [=]() {
                   for (auto r = 0U; r != rounds; ++r) {
                     for (auto i = 0U; i != n_live; ++i) {
                       out->erase(key(r * n_live + i));
                     }
                     add((r + 1U) * n_live);
                   }
                 },
                 check_slots(operation)});
  };
  add_refill("refill", 50'000U);
  add_refill("refill-large", 150'000U);

  // A copy does not need the slots of the deleted entries.
  auto const with_deleted = std::make_shared<map>(*full);
  for (auto i = 0U; i != n; i += 4U) {
    with_deleted->erase(key(i));
  }
  b.push_back({"hash-map", "copy-with-deleted", 3U * n / 4U, clear_out,
               [=]() { *out = map{*with_deleted}; },
               check_slots("copy-with-deleted")});
}

struct string_maps {
  using map = data::hash_map<data::string, std::uint64_t>;

  explicit string_maps(std::uint32_t const n) {
    for (auto i = 0U; i != n; ++i) {
      long_keys_.push_back("key-number-long-" + std::to_string(i));
      short_keys_.push_back("k" + std::to_string(i));
      long_.emplace(data::string{long_keys_.back()}, i);
      short_.emplace(data::string{short_keys_.back()}, i);
    }
    auto random = random_numbers{};
    for (auto i = 0U; i != n; ++i) {
      find_long_.push_back(long_keys_[random(n)]);
      find_short_.push_back(short_keys_[random(n)]);
      find_short_strings_.emplace_back(find_short_.back());
    }
  }

  // Too long to be stored inside of the string object, and short enough.
  std::vector<std::string> long_keys_, short_keys_;
  map long_, short_;

  // What to look for, in random order. The views point to the keys above.
  std::vector<std::string_view> find_long_, find_short_;
  std::vector<data::string> find_short_strings_;
};

void add_hash_map_strings(std::vector<benchmark>& b) {
  using map = string_maps::map;
  constexpr auto const n = 100'000U;
  auto const maps = std::make_shared<string_maps>(n);

  auto const out = std::make_shared<map>();
  b.push_back({"hash-map-strings", "copy", n, [=]() { *out = map{}; },
               [=]() { *out = map{maps->long_}; },
               [=]() {
                 auto sum = std::uint64_t{out->size()};
                 for (auto const& e : *out) {
                   sum += e.second * e.first.size();
                 }
                 return sum;
               }});

  auto const sum = std::make_shared<std::uint64_t>();
  auto const add_find = [&](char const* operation, map string_maps::* m,
                            auto string_maps::* keys) {
    b.push_back({"hash-map-strings",
                 operation,
                 n,
                 {},
                 [=]() {
                   *sum = 0U;
                   for (auto const& k : (*maps).*keys) {
                     *sum = *sum * 3U + ((*maps).*m).find(k)->second;
                   }
                 },
                 [=]() { return *sum; }});
  };
  add_find("find-long", &string_maps::long_, &string_maps::find_long_);
  add_find("find-short", &string_maps::short_, &string_maps::find_short_);
  add_find("find-short-string", &string_maps::short_,
           &string_maps::find_short_strings_);
}

// ---- strings
// -----------------------------------------------------------------

void add_strings(std::vector<benchmark>& b) {
  constexpr auto const n = 1'000U;
  constexpr auto const rounds = 1'000U;
  constexpr auto const sort_rounds = 20U;

  auto const x = std::make_shared<std::vector<data::string>>();
  auto random = random_numbers{};
  for (auto i = 0U; i != n; ++i) {
    x->emplace_back("k" + std::to_string(random(100'000U)));
  }
  auto const y = std::make_shared<std::vector<data::string>>(*x);

  auto const sum = std::make_shared<std::uint64_t>();
  auto const check_sum = [=]() { return *sum; };
  b.push_back({"string-short",
               "equal",
               n * rounds,
               {},
               [=]() {
                 *sum = 0U;
                 for (auto r = 0U; r != rounds; ++r) {
                   for (auto i = 0U; i != n; ++i) {
                     *sum += (*x)[i] == (*y)[i] ? 1U : 0U;
                   }
                   do_not_optimize(x->data());
                 }
               },
               check_sum});
  b.push_back({"string-short",
               "size",
               n * rounds,
               {},
               [=]() {
                 *sum = 0U;
                 for (auto r = 0U; r != rounds; ++r) {
                   for (auto const& s : *x) {
                     *sum += s.size();
                   }
                   do_not_optimize(x->data());
                 }
               },
               check_sum});

  auto const sorted = std::make_shared<std::vector<data::string>>();
  b.push_back({"string-short",
               "sort",
               n * sort_rounds,
               {},
               [=]() {
                 for (auto r = 0U; r != sort_rounds; ++r) {
                   *sorted = *x;
                   std::sort(begin(*sorted), end(*sorted));
                 }
               },
               [=]() {
                 auto h = std::uint64_t{0U};
                 for (auto const& s : *sorted) {
                   h = h * 31U + std::stoul(std::string{s.view().substr(1U)});
                 }
                 return h;
               }});
}

// ---- vectors
// -----------------------------------------------------------------

struct quad {
  cista::hash_t hash(cista::hash_t const seed) const {
    return cista::hash_combine(seed, a, b, c);
  }
  friend bool operator==(quad const& a, quad const& b) {
    return a.a == b.a && a.b == b.b && a.c == b.c;
  }
  std::uint32_t a, b;
  std::uint64_t c;
};

struct plain {
  std::uint32_t a, b;
  std::uint64_t c;
};

void add_vectors(std::vector<benchmark>& b) {
  using ints = data::vector<std::uint64_t>;
  auto const v = std::make_shared<ints>();
  auto const checksum = [=]() {
    auto h = std::uint64_t{v->size()};
    for (auto const x : *v) {
      h = h * 31U + x;
    }
    return h;
  };

  constexpr auto const n = 2'000'000U;
  b.push_back({"vector", "push-back-new-memory", n,
               [=]() {
                 *v = ints{};
                 use_new_memory();
               },
               [=]() {
                 for (auto i = 0U; i != n; ++i) {
                   v->push_back(i);
                 }
               },
               [=]() {
                 reuse_memory();
                 return checksum();
               }});

  constexpr auto const n_erase = 20'000U;
  constexpr auto const rounds = 100U;
  b.push_back({"vector", "erase-first", n_erase * rounds,
               [=]() {
                 *v = ints{};
                 for (auto i = 0U; i != n_erase; ++i) {
                   v->push_back(i);
                 }
               },
               [=]() {
                 for (auto r = 0U; r != rounds; ++r) {
                   v->erase(v->begin());
                 }
               },
               checksum});

  constexpr auto const n_equal = 500'000U;
  auto const is_equal = std::make_shared<bool>();
  auto const add_equal = [&](char const* operation, auto const& zero) {
    using vec = data::vector<std::decay_t<decltype(zero)>>;
    auto const x = std::make_shared<vec>();
    for (auto i = 0U; i != n_equal; ++i) {
      auto e = zero;
      e.a = i;
      e.c = i * 7ULL;
      x->push_back(e);
    }
    auto const y = std::make_shared<vec>(*x);
    b.push_back({"vector",
                 operation,
                 n_equal,
                 {},
                 [=]() { *is_equal = cista::equal_to<vec>{}(*x, *y); },
                 [=]() { return *is_equal ? 1U : 0U; }});
  };
  add_equal("equal", plain{});
  // A type with its own hash function: its operator== decides, so the bytes
  // must not be compared instead.
  add_equal("equal-operator", quad{});
}

// ---- bits
// --------------------------------------------------------------------

void add_bits(std::vector<benchmark>& b) {
  constexpr auto const n_words = 100'000U;
  constexpr auto const n_bits = 64U * n_words;
  auto const sum = std::make_shared<std::uint64_t>();
  auto const check_sum = [=]() { return *sum; };
  auto random = random_numbers{};

  auto const v = std::make_shared<data::bitvec>();
  v->resize(n_bits);
  for (auto i = 0U; i != n_bits / 8U; ++i) {
    v->set(random(n_bits));
  }
  b.push_back({"bitvec",
               "count",
               n_words,
               {},
               [=]() { *sum = v->count(); },
               check_sum});

  constexpr auto const n_set_bits = 4'096U;
  constexpr auto const rounds = 1'000U;
  auto const s = std::make_shared<cista::bitset<n_set_bits>>();
  for (auto i = 0U; i != 300U; ++i) {
    s->set(random(n_set_bits));
  }
  b.push_back({"bitset",
               "for-each-set-bit",
               n_set_bits / 64U * rounds,
               {},
               [=]() {
                 *sum = 0U;
                 for (auto r = 0U; r != rounds; ++r) {
                   s->for_each_set_bit(
                       [&](std::size_t const bit) { *sum += bit; });
                   do_not_optimize(s.get());
                 }
               },
               check_sum});
}

// ---- rtree
// -------------------------------------------------------------------

void add_rtree(std::vector<benchmark>& b) {
  using tree = data::rtree<std::uint64_t>;
  constexpr auto const n = 200'000U;
  constexpr auto const n_search = 100'000U;
  constexpr auto const n_delete = 50'000U;

  auto const points = std::make_shared<std::vector<tree::coord_t>>();
  auto random = random_numbers{};
  for (auto i = 0U; i != n; ++i) {
    auto const x = static_cast<float>(random(100'000U));
    points->push_back({x, static_cast<float>(random(100'000U))});
  }

  auto const search = [=](tree const& t, std::uint32_t const n_queries) {
    auto sum = std::uint64_t{0U};
    for (auto i = 0U; i != n_queries; ++i) {
      auto const& p = (*points)[i];
      t.search({p[0] - 500.F, p[1] - 500.F}, {p[0] + 500.F, p[1] + 500.F},
               [&](auto&&, auto&&, std::uint64_t const x) {
                 sum += x + 1U;
                 return true;
               });
    }
    return sum;
  };

  auto const full = std::make_shared<tree>();
  for (auto i = 0U; i != n; ++i) {
    full->insert((*points)[i], (*points)[i], std::uint64_t{i});
  }

  auto const out = std::make_shared<tree>();
  auto const check_out = [=]() { return search(*out, 1'000U); };
  b.push_back({"rtree", "insert", n, [=]() { *out = tree{}; },
               [=]() {
                 for (auto i = 0U; i != n; ++i) {
                   out->insert((*points)[i], (*points)[i], std::uint64_t{i});
                 }
               },
               check_out});
  // About 20 results each.
  auto const sum = std::make_shared<std::uint64_t>();
  b.push_back({"rtree",
               "search",
               n_search,
               {},
               [=]() { *sum = search(*full, n_search); },
               [=]() { return *sum; }});
  // One or a few results: most of the work is finding the nodes.
  b.push_back({"rtree",
               "search-point",
               n_search,
               {},
               [=]() {
                 auto n_found = std::uint64_t{0U};
                 for (auto i = 0U; i != n_search; ++i) {
                   auto const& p = (*points)[i];
                   full->search(p, p, [&](auto&&, auto&&, std::uint64_t) {
                     ++n_found;
                     return true;
                   });
                 }
                 *sum = n_found;
               },
               [=]() { return *sum; }});
  // The function stops the search: once in a small part of the tree, and once
  // where the first entry of every node is a hit.
  auto const search_first = [=](float const distance) {
    auto x = std::uint64_t{0U};
    for (auto i = 0U; i != n_search; ++i) {
      auto const& p = (*points)[i];
      full->search({p[0] - distance, p[1] - distance},
                   {p[0] + distance, p[1] + distance},
                   [&](auto&&, auto&&, std::uint64_t const el) {
                     x += el + 1U;
                     return false;
                   });
    }
    return x;
  };
  b.push_back({"rtree",
               "search-first",
               n_search,
               {},
               [=]() { *sum = search_first(500.F); },
               [=]() { return *sum; }});
  b.push_back({"rtree",
               "search-first-of-all",
               n_search,
               {},
               [=]() { *sum = search_first(200'000.F); },
               [=]() { return *sum; }});
  b.push_back({"rtree", "delete", n_delete, [=]() { *out = tree{*full}; },
               [=]() {
                 for (auto i = 0U; i != n_delete; ++i) {
                   out->delete_element((*points)[i], (*points)[i],
                                       std::uint64_t{i});
                 }
               },
               check_out});
}

std::vector<benchmark> benchmarks() {
  auto b = std::vector<benchmark>{};
  add_hash_map(b);
  add_hash_map_strings(b);
  add_strings(b);
  add_vectors(b);
  add_bits(b);
  add_rtree(b);
  return b;
}

}  // namespace bench

int main(int argc, char** argv) {
  auto runs = 5U;
  auto filter = std::string{};
  for (auto i = 1; i < argc; ++i) {
    auto const arg = std::string{argv[i]};
    if (arg == "--runs" && i + 1 < argc) {
      runs = static_cast<unsigned>(std::stoul(argv[++i]));
    } else if (arg == "--filter" && i + 1 < argc) {
      filter = argv[++i];
    } else {
      std::fprintf(stderr, "usage: %s [--runs N] [--filter substring]\n",
                   argv[0]);
      return 1;
    }
  }

  auto counter = bench::instr_counter{};
  if (!counter.ok()) {
    std::printf("# instruction counter not available\n");
  }
  std::printf("# container operation ns/run instructions/run n result\n");

  bench::reuse_memory();
  for (auto& b : bench::benchmarks()) {
    auto const name = b.container_ + ' ' + b.operation_;
    if (!filter.empty() && name.find(filter) == std::string::npos) {
      continue;
    }

    // The first run does not count: it warms up the caches and the heap.
    auto best = std::numeric_limits<double>::max();
    auto instr = -1LL;
    for (auto r = 0U; r != runs + 1U; ++r) {
      if (b.prepare_) {
        b.prepare_();
      }
      auto const is_warm_up = r == 0U;
      if (!is_warm_up) {
        counter.start();
      }
      auto const t0 = std::chrono::steady_clock::now();
      b.run_();
      auto const t1 = std::chrono::steady_clock::now();
      if (!is_warm_up) {
        instr = counter.stop();
        best = std::min(
            best, std::chrono::duration<double, std::nano>(t1 - t0).count());
      }
    }
    counter.dump(b.container_, b.operation_.c_str(), runs);

    auto const result = b.result_();
    std::printf("%s %.1f %lld %zu %016llx\n", name.c_str(), best, instr, b.n_,
                static_cast<unsigned long long>(result));
    std::fflush(stdout);
  }
}
