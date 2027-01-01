// Whatever serialize() writes to, the bytes are the same. With reflection, it
// does not use the functions of a cista::buf, but writes to the memory of the
// buffer itself.

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <algorithm>
#include <string>
#include <type_traits>
#include <vector>

#include "doctest.h"

#ifdef SINGLE_HEADER
#include "cista.h"
#else
#include "cista/containers.h"
#include "cista/serialization.h"
#include "cista/targets/file.h"
#endif

#if CISTA_HAS_REFLECTION && !defined(CISTA_NO_DIRECT_SAVE) && \
    !defined(_GLIBCXX_DEBUG) && !defined(_GLIBCXX_SANITIZE_VECTOR)
#define CISTA_TEST_WRITES_TO_MEMORY 1
#else
#define CISTA_TEST_WRITES_TO_MEMORY 0
#endif

#if CISTA_HAS_REFLECTION
#define CISTA_TEST_ATTRIBUTE(name) [[= cista::attr::name]]
#else
#define CISTA_TEST_ATTRIBUTE(name)
#endif

namespace data = cista::offset;

namespace {

// Another type than cista::buf, so all of its functions are called.
struct called_buf : cista::buf<> {};

// Without ZERO_PADDING, padding bytes are saved as they are, and nobody has set
// them. So there are two groups of types: without padding, and with it.
struct item {
  std::uint64_t id_;
  data::string name_;
  data::vector<std::uint32_t> numbers_;
};

struct node {
  std::uint64_t id_;
  data::vector<data::ptr<node>> neighbors_;
  data::ptr<data::string> label_;
};

struct without_padding {
  data::vector<item> items_;
  data::vector<data::unique_ptr<item>> owned_;
  data::vector<data::vector<data::string>> nested_;
  data::vector<data::cstring> cstrings_;
  data::vector<data::u32string> wide_;
  data::array<data::vector<std::uint16_t>, 3U> array_;
  data::vecvec<std::uint32_t, char> vecvec_;
  data::mutable_fws_multimap<std::uint32_t, std::uint16_t> multimap_;
  data::vector<double> doubles_;
  data::vector<std::uint8_t> bytes_;
  data::vector<std::uint8_t> empty_;
  data::unique_ptr<item> null_;
};

struct padded_item {
  std::uint16_t id_;
  item item_;
  std::uint8_t last_;
};

struct with_padding {
  std::uint8_t first_;
  data::vector<padded_item> items_;
  data::vector<data::unique_ptr<padded_item>> owned_;
  data::hash_map<std::uint32_t, data::string> map_;
  data::hash_set<data::string> set_;
  data::vector<cista::variant<std::uint64_t, data::string>> variants_;
  data::vector<cista::optional<data::string>> optionals_;
  data::vector<cista::pair<std::uint8_t, data::string>> pairs_;
  data::vector<cista::tuple<std::uint8_t, data::string>> tuples_;
  data::bitvec bits_;
};

struct small_end {
  data::string text_;
  data::vector<std::uint16_t> numbers_;
};

struct graph {
  data::vector<data::unique_ptr<node>> nodes_;
  cista::offset::indexed_vector<data::string> labels_;
};

data::string text(std::uint32_t const i) {
  return data::string{i % 3U == 0U ? std::string{"short"}
                                   : std::string(10U + i % 40U, 'x')};
}

item make_item(std::uint32_t const i) {
  auto x = item{i, text(i), {}};
  x.numbers_.resize(i % 7U, i);
  return x;
}

padded_item make_padded_item(std::uint32_t const i) {
  return {static_cast<std::uint16_t>(i), make_item(i),
          static_cast<std::uint8_t>(i)};
}

without_padding make_without_padding(std::uint32_t const n) {
  auto x = without_padding{};
  x.nested_.resize(5U);
  for (auto i = 0U; i != n; ++i) {
    x.items_.emplace_back(make_item(i));
    x.owned_.emplace_back(i % 5U == 0U ? data::unique_ptr<item>{}
                                       : data::make_unique<item>(make_item(i)));
    x.nested_[i % 4U].emplace_back(text(i));
    x.cstrings_.emplace_back(text(i).str());
    x.wide_.emplace_back(std::u32string(i % 9U, U'x'));
    x.array_[i % 2U].push_back(static_cast<std::uint16_t>(i));
    x.vecvec_.emplace_back(std::string(i % 4U, 'v'));
    x.multimap_[i % 6U].push_back(static_cast<std::uint16_t>(i));
    x.doubles_.push_back(i / 2.0);
    x.bytes_.push_back(static_cast<std::uint8_t>(i));
  }
  return x;
}

with_padding make_with_padding(std::uint32_t const n) {
  auto x = with_padding{};
  x.first_ = 1U;
  for (auto i = 0U; i != n; ++i) {
    x.items_.emplace_back(make_padded_item(i));
    x.owned_.emplace_back(
        i % 5U == 0U ? data::unique_ptr<padded_item>{}
                     : data::make_unique<padded_item>(make_padded_item(i)));
    x.map_.emplace(i, text(i));
    x.set_.emplace(data::string{std::to_string(i) + " is an element"});
    x.variants_.emplace_back();
    if (i % 2U == 0U) {
      x.variants_.back() = std::uint64_t{i};
    } else {
      x.variants_.back() = text(i);
    }
    x.optionals_.emplace_back();
    if (i % 2U == 0U) {
      x.optionals_.back() = text(i);
    }
    x.pairs_.emplace_back(
        cista::pair<std::uint8_t, data::string>{std::uint8_t{3U}, text(i)});
    x.tuples_.emplace_back(
        cista::tuple<std::uint8_t, data::string>{std::uint8_t{4U}, text(i)});
    x.bits_.resize(i + 1U);
    x.bits_.set(i, i % 3U == 0U);
  }
  return x;
}

// A user function that only takes one kind of context.
struct custom {
  std::uint32_t x_;
};
template <typename Ctx>
void serialize(Ctx& c, custom const* origin, cista::offset_t const pos) {
  static_assert(std::is_same_v<decltype(c.t_), cista::buf<>&>);
  c.write(pos, origin->x_ + 1U);
}

// An anonymous union: reflection cannot read the members. But serialize() is
// a function of the user, too.
struct tagged {
  std::uint32_t tag_;
  union {
    std::uint32_t number_;
    float real_;
  };
  data::string text_;
};
template <typename Ctx>
void serialize(Ctx& c, tagged const* origin, cista::offset_t const pos) {
  cista::serialize(c, &origin->text_, pos + cista_member_offset(tagged, text_));
}

struct alignas(64) line {
  data::array<std::uint32_t, 16U> x_;  // no padding
};
struct labeled_line {
  data::string label_;
  data::unique_ptr<line> line_;
};

#if CISTA_TEST_WRITES_TO_MEMORY
template <typename T>
inline constexpr bool writes_to_memory = cista::detail::can_save_to_memory<
    cista::serialization_context<cista::buf<>, cista::mode::NONE>, cista::buf<>,
    T>();
static_assert(writes_to_memory<without_padding>);
static_assert(writes_to_memory<with_padding>);
static_assert(writes_to_memory<labeled_line>);
static_assert(!writes_to_memory<data::vector<custom>>);
static_assert(!writes_to_memory<data::vector<tagged>>);
#endif

graph make_graph(std::uint32_t const n) {
  auto g = graph{};
  for (auto i = 0U; i != n; ++i) {
    g.nodes_.emplace_back(data::make_unique<node>());
    g.nodes_.back()->id_ = i;
    g.labels_.emplace_back(text(i));
  }
  for (auto i = 0U; i != n; ++i) {
    g.nodes_[i]->neighbors_.push_back(g.nodes_[i * 7U % n].get());
    g.nodes_[i]->neighbors_.push_back(nullptr);
    g.nodes_[i]->neighbors_.push_back(g.nodes_[(i + 1U) % n].get());
    g.nodes_[i]->label_ = &g.labels_[i * 5U % n];
  }
  return g;
}

template <typename Buf>
bool is_equal(Buf const& a, cista::byte_buf const& b) {
  return a.size() == b.size() && std::equal(b.begin(), b.end(), a.data());
}

template <cista::mode Mode, typename T>
void check_targets(T const& value) {
  constexpr auto const FILENAME = "save_target_test.bin";

  auto called = called_buf{};
  cista::serialize<Mode>(called, value);
  auto const& expected = called.buf_;

  // Memory that is new, too small, used before, and more than enough.
  auto const saved = cista::serialize<Mode>(value);
  CHECK(saved == expected);
#if CISTA_TEST_WRITES_TO_MEMORY
  if constexpr (writes_to_memory<T>) {
    CHECK(saved.capacity() == saved.size());
  }
#endif
  auto b = cista::buf{};
  b.reserve(1U);
  cista::serialize<Mode>(b, value);
  CHECK(b.buf_ == expected);
  std::fill(b.buf_.begin(), b.buf_.end(), std::uint8_t{0xFFU});
  b.reset();
  cista::serialize<Mode>(b, value);
  CHECK(b.buf_ == expected);
  b = cista::buf{};
  b.reserve(2U * expected.size());
  cista::serialize<Mode>(b, value);
  CHECK(b.buf_ == expected);

  {
    auto f = cista::file{FILENAME, "w+"};
    cista::serialize<Mode>(f, value);
    CHECK(is_equal(f.content(), expected));
  }
  CHECK(std::remove(FILENAME) == 0);

  // Behind something else.
  auto called_behind = called_buf{};
  called_behind.write("abc", 3U);
  cista::serialize<Mode>(called_behind, value);
  auto behind = cista::buf{};
  behind.write("abc", 3U);
  cista::serialize<Mode>(behind, value);
  CHECK(behind.buf_ == called_behind.buf_);
}

// A cista::buffer: the bytes between two objects are only set with ZERO_PADDING
// or with reflection.
template <cista::mode Mode, typename T>
void check_buffer(T const& value) {
  auto const expected = cista::serialize<Mode>(value);
  auto b = cista::buf<cista::buffer>{};
  for (auto i = 0U; i != 3U; ++i) {
    b.reset();
    cista::serialize<Mode>(b, value);
    CHECK(is_equal(b.buf_, expected));
    std::fill(b.buf_.begin(), b.buf_.end(), std::uint8_t{0xFFU});
  }
}

template <typename T>
void check_modes(T const& value) {
  using cista::mode;
  check_targets<mode::NONE>(value);
  check_targets<mode::WITH_INTEGRITY>(value);
  check_targets<mode::SERIALIZE_BIG_ENDIAN>(value);
#if CISTA_HAS_REFLECTION && !defined(CISTA_NO_DIRECT_SAVE)
  check_buffer<mode::NONE>(value);
#endif
}

template <typename T>
void check_modes_with_zero_padding(T const& value) {
  using cista::mode;
  check_targets<mode::ZERO_PADDING>(value);
  check_targets<mode::ZERO_PADDING | mode::WITH_STATIC_VERSION |
                mode::WITH_INTEGRITY>(value);
  check_targets<mode::ZERO_PADDING | mode::SERIALIZE_BIG_ENDIAN>(value);
  check_buffer<mode::ZERO_PADDING>(value);
}

}  // namespace

TEST_CASE("the same bytes for every target: types without padding") {
  auto const x = make_without_padding(100U);
  check_modes(without_padding{});
  check_modes(x);
  check_modes_with_zero_padding(x);
}

TEST_CASE("the same bytes for every target: types with padding") {
  check_modes_with_zero_padding(with_padding{});
  check_modes_with_zero_padding(make_with_padding(100U));
}

TEST_CASE("the same bytes for every target: pointers") {
  auto const x = make_graph(100U);
  check_modes(x);
  check_modes_with_zero_padding(x);
}

// A gap of a few bytes, and only a few bytes behind it.
TEST_CASE("the same bytes for every target: a gap at the end") {
  for (auto i = 0U; i != 48U; ++i) {
    auto x = small_end{data::string{std::string(16U + i / 3U, 'x')}, {}};
    x.numbers_.resize(1U + i % 3U, std::uint16_t{0xFFFFU});
    check_targets<cista::mode::NONE>(x);
    check_buffer<cista::mode::ZERO_PADDING>(x);
  }
}

TEST_CASE("the same bytes for every target: a type with its own function") {
  auto x = data::vector<tagged>{};
  for (auto i = 0U; i != 40U; ++i) {
    x.emplace_back();
    x.back().tag_ = 0U;
    x.back().number_ = i;
    x.back().text_ = text(i);
  }
  check_targets<cista::mode::NONE>(x);
}

// The blocks of the elements that come next are loaded ahead, 16 elements at a
// time, if they are far from each other.
TEST_CASE("the same bytes for every target: scattered blocks") {
  for (auto const n : {1U, 2U, 15U, 16U, 17U, 18U, 31U, 32U, 33U, 34U, 50U}) {
    auto x = data::vector<item>{};
    auto y = data::vector<data::unique_ptr<item>>{};
    for (auto i = 0U; i != n; ++i) {
      x.emplace_back(item{i, text(i), {}});
      x.back().numbers_.resize(1100U, i);
      y.emplace_back(i % 7U == 0U ? data::unique_ptr<item>{}
                                  : data::make_unique<item>(make_item(i)));
    }
    check_targets<cista::mode::NONE>(x);
    check_targets<cista::mode::NONE>(y);
  }
}

// The elements have vectors of their own, with fewer and with more elements
// than are loaded ahead. All of them are at random places.
TEST_CASE("the same bytes for every target: scattered blocks in two levels") {
  struct owner {
    std::uint64_t id_;
    data::vector<data::string> texts_;
    data::unique_ptr<item> item_;
  };
  for (auto const n : {1U,  5U,  6U,  7U,  8U,  16U, 17U, 21U, 22U, 23U, 24U,
                       32U, 33U, 38U, 39U, 50U, 64U, 65U, 70U, 71U, 90U}) {
    auto x = data::vector<owner>{};
    for (auto i = 0U; i != n; ++i) {
      auto const order = i * 7U % n;
      x.emplace_back(owner{order, {}, {}});
      for (auto j = 0U; j != order * 5U % 19U; ++j) {
        x.back().texts_.emplace_back(text(j));
      }
      if (order % 3U != 0U) {
        x.back().item_ = data::make_unique<item>(make_item(order));
      }
    }
    for (auto i = 0U; i != n; ++i) {
      std::swap(x[i], x[i * 11U % n]);
    }
    check_targets<cista::mode::NONE>(x);
    check_targets<cista::mode::SERIALIZE_BIG_ENDIAN>(x);
  }
}

// Only the function below knows what el_ of such a vector is: no address.
namespace handles {
struct handle {
  data::string text_;
};
template <typename Ctx>
void serialize(Ctx& c, data::vector<handle> const*, cista::offset_t const pos) {
  using Type = data::vector<handle>;
  c.write(pos + cista_member_offset(Type, el_), cista::NULLPTR_OFFSET);
  c.write(pos + cista_member_offset(Type, used_size_), Type::size_type{0U});
  c.write(pos + cista_member_offset(Type, allocated_size_),
          Type::size_type{0U});
  c.write(pos + cista_member_offset(Type, self_allocated_), false);
}
}  // namespace handles

// Nobody may read the elements of a container that has a function of its own,
// or that is not saved at all: not even to load something ahead.
TEST_CASE("save scattered blocks next to containers that cannot be read") {
  struct CISTA_TEST_ATTRIBUTE(reflect) owner {
    data::vector<data::string> texts_;
    data::vector<handles::handle> handles_;
    CISTA_TEST_ATTRIBUTE(skip) data::vector<data::string> skipped_;
  };
  constexpr auto const kSize = 200U;
  auto texts = std::vector<data::string>{};
  for (auto i = 0U; i != 37U * kSize; ++i) {
    texts.emplace_back(text(30U + i % 9U));
  }
  auto x = data::vector<owner>{};
  for (auto i = 0U; i != kSize; ++i) {
    x.emplace_back();
    x.back().texts_.emplace_back(std::move(texts[i * 1009U % texts.size()]));
  }
  auto const set_invalid = [&](bool const invalid) {
    for (auto& o : x) {
      auto const n = invalid ? 3U : 0U;
      o.handles_.used_size_ = n;
      o.handles_.el_ =
          invalid ? reinterpret_cast<handles::handle*>(std::uintptr_t{8U})
                  : nullptr;
#if CISTA_HAS_REFLECTION
      o.skipped_.used_size_ = n;
      o.skipped_.el_ = invalid
                           ? reinterpret_cast<data::string*>(std::uintptr_t{8U})
                           : nullptr;
#endif
    }
  };
  set_invalid(true);
  auto buf = cista::serialize(x);
  set_invalid(false);

  auto const* const y = cista::deserialize<data::vector<owner>>(buf);
  REQUIRE(y->size() == kSize);
  for (auto i = 0U; i != kSize; ++i) {
    CHECK((*y)[i].texts_[0U] == x[i].texts_[0U]);
    CHECK((*y)[i].handles_.empty());
    CHECK((*y)[i].skipped_.empty());
  }
}

TEST_CASE("the same bytes for every target: growing often") {
  auto v = data::vector<item>{};
  for (auto i = 0U; i != 20000U; ++i) {
    v.emplace_back(make_item(i));
  }
  check_targets<cista::mode::NONE>(v);
}

TEST_CASE("a user function gets the target that has been passed") {
  auto v = data::vector<custom>{};
  v.resize(10U, custom{7U});
  auto const b = cista::serialize(v);
  auto x = std::uint32_t{0U};
  std::memcpy(&x, b.data() + b.size() - sizeof(x), sizeof(x));
  CHECK(x == 8U);
}

#if CISTA_TEST_WRITES_TO_MEMORY
// Positions are aligned to addresses. This only works for more than what
// malloc() guarantees if the memory never moves while saving.
TEST_CASE("save objects with a large alignment") {
  auto v = data::vector<labeled_line>{};
  auto saved = std::vector<cista::byte_buf>{};  // Every one somewhere else.
  for (auto n = 1U; n != 40U; ++n) {
    v.emplace_back();
    v.back().label_ = text(n);
    v.back().line_ = data::make_unique<line>(line{{n}});

    saved.emplace_back(cista::serialize<cista::mode::WITH_INTEGRITY>(v));
    auto& b = saved.back();
    CHECK(b.capacity() - b.size() < 2U * alignof(line));

    auto const& loaded = *cista::deserialize<data::vector<labeled_line>,
                                             cista::mode::WITH_INTEGRITY>(b);
    REQUIRE(loaded.size() == n);
    for (auto i = 0U; i != n; ++i) {
      auto const* const x = loaded[i].line_.get();
      REQUIRE(reinterpret_cast<std::uintptr_t>(x) % alignof(line) == 0U);
      CHECK(x->x_[0U] == i + 1U);
      CHECK(loaded[i].label_ == text(i + 1U));
    }
  }
}
#endif
