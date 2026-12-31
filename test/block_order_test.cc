// serialize() writes memory blocks in the order in which deserialize() visits
// them. If a buffer keeps to it, no two blocks overlap, and the first pass has
// checked everything. Otherwise, there is a second pass.

#include <cstdint>
#include <cstring>
#include <algorithm>
#include <array>
#include <string>
#include <type_traits>
#include <vector>

#include "doctest.h"

#ifdef SINGLE_HEADER
#include "cista.h"
#else
#include "cista/containers.h"
#include "cista/serialization.h"
#endif

using cista::mode;

namespace {

struct in_offset {
  template <typename T>
  using vector = cista::offset::vector<T>;
  template <typename T>
  using unique_ptr = cista::offset::unique_ptr<T>;
  template <typename K, typename V>
  using hash_map = cista::offset::hash_map<K, V>;
  template <typename T>
  using vecvec = cista::offset::vecvec<std::uint32_t, T>;
  using string = cista::offset::string;
  using cstring = cista::offset::cstring;

  template <typename T>
  static unique_ptr<T> make(T x) {
    return cista::offset::make_unique<T>(std::move(x));
  }
};

struct in_raw {
  template <typename T>
  using vector = cista::raw::vector<T>;
  template <typename T>
  using unique_ptr = cista::raw::unique_ptr<T>;
  template <typename K, typename V>
  using hash_map = cista::raw::hash_map<K, V>;
  template <typename T>
  using vecvec = cista::raw::vecvec<std::uint32_t, T>;
  using string = cista::raw::string;
  using cstring = cista::raw::cstring;

  template <typename T>
  static unique_ptr<T> make(T x) {
    return cista::raw::make_unique<T>(std::move(x));
  }
};

template <typename N>
struct item {
  std::uint32_t id_;
  typename N::string name_;
  typename N::template vector<std::uint32_t> numbers_;
};

template <typename N>
struct all {
  typename N::template vector<item<N>> items_;
  typename N::template vector<typename N::template unique_ptr<item<N>>> owned_;
  typename N::template hash_map<std::uint32_t, typename N::string> map_;
  typename N::template hash_map<std::uint32_t, std::uint32_t> empty_map_;
  typename N::template vector<typename N::cstring> cstrings_;
  typename N::template vecvec<std::uint16_t> vecvec_;
  typename N::template vector<cista::variant<std::uint32_t, typename N::string>>
      variants_;
  typename N::template vector<cista::optional<typename N::string>> optionals_;
  typename N::template vector<cista::tuple<std::uint32_t, typename N::string>>
      tuples_;
  typename N::template vector<std::uint64_t> empty_;
  typename N::string last_;
};

template <typename N>
all<N> make_all() {
  auto x = all<N>{};
  for (auto i = 0U; i != 40U; ++i) {
    auto const text = std::string(i, 'x');
    auto it = item<N>{i, typename N::string{text}, {}};
    it.numbers_.resize(i % 5U, i);
    x.items_.emplace_back(it);
    x.owned_.emplace_back(N::make(it));
    x.owned_.emplace_back();
    x.map_.emplace(i, typename N::string{text});
    x.cstrings_.emplace_back(text);
    x.vecvec_.emplace_back(std::vector<std::uint16_t>(i % 4U));
    x.variants_.emplace_back();
    x.variants_.back() = typename N::string{text};
    x.optionals_.emplace_back();
    x.optionals_.back() = typename N::string{text};
    x.tuples_.emplace_back();
    cista::get<0>(x.tuples_.back()) = i;
    cista::get<1>(x.tuples_.back()) = typename N::string{text};
  }
  x.last_ = typename N::string{"the end of the buffer"};
  return x;
}

template <typename T>
T* root_of(cista::byte_buf& b, mode const m) {
  return reinterpret_cast<T*>(b.data() + cista::root_start<T>(m));
}

template <typename N>
void check_loaded(all<N> const& x) {
  REQUIRE(x.items_.size() == 40U);
  CHECK(x.items_[39U].numbers_[3U] == 39U);
  CHECK(x.owned_[78U]->name_ == std::string(39U, 'x'));
  CHECK(x.map_.at(39U) == std::string(39U, 'x'));
  CHECK(x.last_ == "the end of the buffer");
}

struct two_vectors {
  cista::offset::vector<std::uint64_t> a_, b_;
};

#if CISTA_HAS_REFLECTION && !defined(CISTA_NO_BLOCK_ORDER)

template <typename T, mode Mode>
inline constexpr bool follows_order = cista::detail::can_follow_order_v<
    cista::deserialization_context<Mode>,
    cista::deep_check_context<Mode | mode::_PHASE_II>, T>;

// Runs only the first pass. Returns true if there is no need for another one.
template <typename T, mode Mode>
bool is_one_pass_enough(cista::byte_buf& b) {
  static_assert(follows_order<T, Mode>);
  auto* const root = root_of<T>(b, Mode);
  auto const c =
      cista::detail::ordered_context<Mode>{b.data(), b.data() + b.size(), root};
  cista::detail::deserialize_all(c, root);
  return c.is_in_order();
}

#endif

template <typename N, mode Mode>
void check_all() {
  auto const x = make_all<N>();
  auto b = cista::serialize<Mode>(x);
  check_loaded(*cista::deserialize<all<N>, Mode>(b));
#if CISTA_HAS_REFLECTION && !defined(CISTA_NO_BLOCK_ORDER)
  if constexpr (follows_order<all<N>, Mode>) {
    b = cista::serialize<Mode>(x);
    CHECK(is_one_pass_enough<all<N>, Mode>(b));
    check_loaded(*root_of<all<N>>(b, Mode));

    auto const empty = all<N>{};
    b = cista::serialize<Mode>(empty);
    CHECK(is_one_pass_enough<all<N>, Mode>(b));
  }
#endif
}

// Exchanges the blocks of the vectors, which have the same size.
void exchange_blocks(cista::byte_buf& b, mode const m) {
  auto* const x = root_of<two_vectors>(b, m);
  auto const start =
      static_cast<std::ptrdiff_t>(cista::root_start<two_vectors>(m)) +
      static_cast<std::ptrdiff_t>(sizeof(two_vectors));
  auto const middle =
      start + (static_cast<std::ptrdiff_t>(b.size()) - start) / 2;
  std::rotate(begin(b) + start, begin(b) + middle, end(b));

  auto const move = [&](cista::offset_t& offset, std::ptrdiff_t const by) {
    offset = cista::convert_endian<mode::SERIALIZE_BIG_ENDIAN>(
        cista::convert_endian<mode::SERIALIZE_BIG_ENDIAN>(offset) +
        static_cast<cista::offset_t>(by));
  };
  move(x->a_.el_.offset_, middle - start);
  move(x->b_.el_.offset_, start - middle);
}

#if CISTA_HAS_REFLECTION && !defined(CISTA_NO_BLOCK_ORDER)

struct chain {
  cista::offset::vector<chain> next_;
};

struct with_check {
  bool cista_is_consistent() const { return true; }
  cista::offset::vector<std::uint32_t> v_;
};
struct with_members {
  auto cista_members() { return std::tie(v_); }
  cista::offset::vector<std::uint32_t> v_;
};
struct with_function {
  cista::offset::vector<std::uint32_t> v_;
};
template <typename Ctx>
void check_state(Ctx const&, with_function*) {}
struct for_second_pass {
  cista::offset::vector<std::uint32_t> v_;
};
template <mode Mode>
void check_state(cista::deep_check_context<Mode> const&, for_second_pass*) {}

constexpr auto const BIG = mode::SERIALIZE_BIG_ENDIAN;
static_assert(follows_order<two_vectors, BIG>);
static_assert(follows_order<all<in_offset>, BIG>);
#ifndef CISTA_TEST_NO_RAW_SERIALIZATION
static_assert(follows_order<all<in_raw>, mode::NONE>);
#endif
static_assert(follows_order<cista::offset::vecvec<std::uint32_t, char>, BIG>);
static_assert(follows_order<cista::offset::vector<cista::bitset<100U>>, BIG>);

// Functions of the user can access anything.
static_assert(!follows_order<cista::offset::vector<with_check>, BIG>);
static_assert(!follows_order<cista::offset::vector<with_members>, BIG>);
static_assert(!follows_order<cista::offset::vector<with_function>, BIG>);
static_assert(!follows_order<cista::offset::vector<for_second_pass>, BIG>);

// There is no second pass in the first two cases, and always one in the last.
static_assert(!follows_order<two_vectors, mode::NONE>);
static_assert(!follows_order<two_vectors, BIG | mode::UNCHECKED>);
static_assert(!follows_order<two_vectors, BIG | mode::DEEP_CHECK>);

#endif

}  // namespace

TEST_CASE("block order: serialize and deserialize have the same") {
  check_all<in_offset, mode::NONE>();
  check_all<in_offset, mode::SERIALIZE_BIG_ENDIAN>();
  check_all<in_offset, mode::SERIALIZE_BIG_ENDIAN | mode::WITH_INTEGRITY |
                           mode::WITH_STATIC_VERSION | mode::ZERO_PADDING>();
#ifndef CISTA_TEST_NO_RAW_SERIALIZATION
  check_all<in_raw, mode::NONE>();
  check_all<in_raw, mode::SERIALIZE_BIG_ENDIAN>();
#endif
}

#if CISTA_HAS_REFLECTION && !defined(CISTA_NO_BLOCK_ORDER)

TEST_CASE("block order: what counts as in order") {
  using context = cista::detail::ordered_context<mode::SERIALIZE_BIG_ENDIAN>;
  alignas(16) auto buf = std::array<std::uint8_t, 256U>{};
  auto const start = [&] {
    return context{buf.data(), buf.data() + buf.size(),
                   reinterpret_cast<std::uint64_t const*>(buf.data())};
  };
  auto const block = [&](context const& c, std::size_t const pos,
                         std::size_t const size) {
    c.check_block(reinterpret_cast<std::uint32_t*>(buf.data() + pos), size);
    return c.is_in_order();
  };

  auto const c = start();
  CHECK(block(c, 8U, 8U));
  CHECK(block(c, 16U, 0U));
  CHECK(block(c, 20U, 100U));  // a gap
  c.check_block(static_cast<std::uint32_t*>(nullptr), 0U);
  CHECK(block(c, 120U, 136U));  // up to the end
  CHECK(block(c, 256U, 0U));
  CHECK(c.unclaimed_ == 12U);
  CHECK(!block(c, 8U, 8U));
  CHECK(c.unclaimed_ == 4U);
  CHECK_THROWS(block(c, 8U, 8U));  // more than the buffer has

  SUBCASE("the memory of the root") { CHECK(!block(start(), 4U, 4U)); }

  SUBCASE("one byte of the block before") {
    auto const x = start();
    CHECK(block(x, 8U, 9U));
    CHECK(!block(x, 16U, 4U));
    CHECK(!block(x, 100U, 4U));  // it stays like this
  }

  SUBCASE("the block before") {
    auto const x = start();
    CHECK(block(x, 100U, 4U));
    CHECK(!block(x, 96U, 4U));
  }

  SUBCASE("a size without a pointer") {
    auto const x = start();
    x.check_block(static_cast<std::uint32_t*>(nullptr), 4U);
    CHECK(!x.is_in_order());
  }

  SUBCASE("errors") {
    CHECK_THROWS(block(start(), 252U, 8U));
    CHECK_THROWS(block(start(), 300U, 0U));
    CHECK_THROWS(block(start(), 10U, 4U));
    CHECK_THROWS(block(start(), 8U, ~std::size_t{0U}));
    CHECK_THROWS(
        start().check_block(static_cast<std::uint32_t*>(nullptr), 300U));
    CHECK_THROWS(start().check_block(
        reinterpret_cast<std::uint32_t*>(buf.data() - 16), 4U));
  }
}

TEST_CASE("block order: deeply nested data are loaded later") {
  auto x = chain{};
  auto* last = &x;
  for (auto i = 0U; i != 20U; ++i) {
    last->next_.resize(2U);
    last = &last->next_[0U];
  }
  auto b = cista::serialize<mode::SERIALIZE_BIG_ENDIAN>(x);
  CHECK(is_one_pass_enough<chain, mode::SERIALIZE_BIG_ENDIAN>(b));

  for (auto i = 0U; i != 20U; ++i) {
    last->next_.resize(2U);
    last = &last->next_[0U];
  }
  b = cista::serialize<mode::SERIALIZE_BIG_ENDIAN>(x);
  CHECK(!is_one_pass_enough<chain, mode::SERIALIZE_BIG_ENDIAN>(b));
  b = cista::serialize<mode::SERIALIZE_BIG_ENDIAN>(x);
  CHECK_NOTHROW(cista::deserialize<chain, mode::SERIALIZE_BIG_ENDIAN>(b));
}

TEST_CASE("block order: exchanged blocks need a second pass") {
  constexpr auto const kMode = mode::SERIALIZE_BIG_ENDIAN;
  auto x = two_vectors{};
  x.a_.resize(3U, 1U);
  x.b_.resize(3U, 2U);
  auto b = cista::serialize<kMode>(x);
  exchange_blocks(b, kMode);
  CHECK(!is_one_pass_enough<two_vectors, kMode>(b));
}

#endif

TEST_CASE("block order: exchanged blocks can be loaded") {
  constexpr auto const kMode = mode::SERIALIZE_BIG_ENDIAN;
  auto x = two_vectors{};
  x.a_.resize(3U, 1U);
  x.b_.resize(3U, 2U);
  auto b = cista::serialize<kMode>(x);
  exchange_blocks(b, kMode);

  auto const& loaded = *cista::deserialize<two_vectors, kMode>(b);
  CHECK(loaded.b_.begin() < loaded.a_.begin());
  CHECK(loaded.a_ == x.a_);
  CHECK(loaded.b_ == x.b_);
}

struct map_and_numbers {
  cista::offset::hash_map<std::uint32_t, std::uint32_t> map_;
  cista::offset::vector<std::uint32_t> numbers_;
};

// An empty table refers to a block with 16 control bytes. If they are numbers
// of a vector, too, converting the numbers moves the end of the table.
TEST_CASE("block order: numbers in the control bytes of an empty table") {
  constexpr auto const kMode = mode::SERIALIZE_BIG_ENDIAN;
  auto x = map_and_numbers{};
  x.numbers_.resize(4U, 0U);
  auto b = cista::serialize<kMode>(x);
  auto copy = b;
  CHECK_NOTHROW(cista::deserialize<map_and_numbers, kMode>(copy));

  auto* const root = root_of<map_and_numbers>(b, kMode);
  auto const ctrl = reinterpret_cast<std::uint8_t*>(&root->map_.ctrl_) +
                    cista::convert_endian<kMode>(root->map_.ctrl_.offset_);
  root->numbers_.el_.offset_ =
      cista::convert_endian<kMode>(static_cast<cista::offset_t>(
          ctrl - reinterpret_cast<std::uint8_t*>(&root->numbers_.el_)));
  CHECK_THROWS(cista::deserialize<map_and_numbers, kMode>(b));
}

// A container that refers to more elements than it has. The numbers are only
// wrong after they have been converted.
template <typename Map, mode Mode>
void check_inconsistent() {
  auto x = Map{};
  x.emplace_back(std::vector<std::uint16_t>{1U, 2U, 3U});
  x.emplace_back(std::vector<std::uint16_t>{4U, 5U});
  auto b = cista::serialize<Mode>(x);
  CHECK_NOTHROW(cista::deserialize<Map, Mode>(b));

  x.bucket_starts_[2U] = 1000U;
  b = cista::serialize<Mode>(x);
  CHECK_THROWS(cista::deserialize<Map, Mode>(b));
}

TEST_CASE("block order: inconsistent containers") {
  using offset_map = in_offset::vecvec<std::uint16_t>;
  check_inconsistent<offset_map, mode::NONE>();
  check_inconsistent<offset_map, mode::SERIALIZE_BIG_ENDIAN>();
  check_inconsistent<offset_map,
                     mode::SERIALIZE_BIG_ENDIAN | mode::DEEP_CHECK>();
#ifndef CISTA_TEST_NO_RAW_SERIALIZATION
  using raw_map = in_raw::vecvec<std::uint16_t>;
  check_inconsistent<raw_map, mode::NONE>();
  check_inconsistent<raw_map, mode::SERIALIZE_BIG_ENDIAN>();
#endif
}
