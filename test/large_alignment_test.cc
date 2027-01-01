// Elements with a larger alignment than the one that malloc() guarantees. They
// have to be aligned in the object, not only in the buffer.

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <array>
#include <initializer_list>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include "doctest.h"

#ifdef SINGLE_HEADER
#include "cista.h"
#else
#include "cista/containers.h"
#include "cista/mmap.h"
#include "cista/serialization.h"
#include "cista/targets/file.h"
#endif

namespace data = cista::offset;

namespace large_alignment_test {

template <std::size_t Alignment>
struct alignas(Alignment) block {
  data::array<std::uint64_t, Alignment / sizeof(std::uint64_t)> x_;
};

// Owns memory that has to be aligned, too.
struct alignas(64) record {
  data::string name_;
  data::vector<block<32U>> blocks_;
};

static_assert(alignof(block<32U>) > alignof(std::max_align_t));
static_assert(std::is_trivially_copyable_v<block<64U>>);
static_assert(!std::is_trivially_copyable_v<record>);

template <typename T>
T make(std::uint32_t const i) {
  auto x = T{};
  if constexpr (std::is_same_v<T, record>) {
    x.name_ = data::string{"the name of a record: " + std::to_string(i)};
    x.blocks_.resize(i % 4U + 1U);
    for (auto& b : x.blocks_) {
      b = make<block<32U>>(i);
    }
  } else {
    for (auto j = 0U; j != x.x_.size(); ++j) {
      x.x_[j] = i + j;
    }
  }
  return x;
}

// volatile: compilers know that a T is aligned, and would remove the check.
template <typename T>
bool is_aligned(T const& x) {
  auto const volatile address = reinterpret_cast<std::uintptr_t>(&x);
  return address % alignof(T) == 0U;
}

template <std::size_t Alignment>
bool is_value(block<Alignment> const& x, std::uint32_t const i) {
  return is_aligned(x) && x.x_[0U] == i && x.x_.back() == i + x.x_.size() - 1U;
}

bool is_value(record const& x, std::uint32_t const i) {
  auto valid = is_aligned(x) &&
               x.name_ == "the name of a record: " + std::to_string(i) &&
               x.blocks_.size() == i % 4U + 1U;
  for (auto const& b : x.blocks_) {
    valid = valid && is_value(b, i);
  }
  return valid;
}

template <typename Vec>
void check_values(Vec const& v, std::vector<std::uint32_t> const& expected) {
  REQUIRE(v.size() == expected.size());
  for (auto i = 0U; i != v.size(); ++i) {
    CAPTURE(i);
    REQUIRE(is_value(v[typename Vec::access_type{i}], expected[i]));
  }
}

template <typename Vec>
Vec make_vector(std::vector<std::uint32_t> const& values) {
  auto v = Vec{};
  for (auto const i : values) {
    v.push_back(make<typename Vec::value_type>(i));
  }
  return v;
}

// By chance, malloc() returns an address that fits. But not for all of them.
template <typename Vec>
void check_growing() {
  using T = typename Vec::value_type;
  auto vectors = std::array<Vec, 8U>{};
  for (auto& v : vectors) {
    auto expected = std::vector<std::uint32_t>{};
    for (auto i = 0U; i != 20U; ++i) {
      expected.push_back(i);
      if (i % 2U == 0U) {
        auto const x = make<T>(i);
        v.push_back(x);
      } else if (i % 3U == 0U) {
        v.push_back(make<T>(i));
      } else {
        v.emplace_back(make<T>(i));
      }
      check_values(v, expected);
    }
  }
}

// resize(n, x) takes x by value. MSVC rejects this for very large alignments,
// and for 32 bits (C2719).
template <typename T>
constexpr bool can_pass_by_value() {
#ifdef _MSC_VER
  return sizeof(void*) == 8U && alignof(T) <= 64U;
#else
  return true;
#endif
}

template <typename Vec>
void check_new_memory() {
  using T = typename Vec::value_type;
  for (auto n = 1U; n != 10U; ++n) {
    CAPTURE(n);
    auto reserved = Vec{};
    reserved.reserve(n);
    CHECK(is_aligned(*reserved.data()));

    auto resized = Vec{};
    resized.resize(n);
    CHECK(is_aligned(*resized.data()));
    resized.resize(4U * n);
    CHECK(is_aligned(resized.back()));

    if constexpr (can_pass_by_value<T>()) {
      auto filled = Vec{};
      filled.resize(n, make<T>(3U));
      check_values(filled, std::vector<std::uint32_t>(n, 3U));
    }
  }
}

template <typename Vec>
void check_copy_and_move() {
  using T = typename Vec::value_type;
  auto const source = make_vector<Vec>({1U, 2U, 3U});
  auto const copy = Vec{source};
  check_values(copy, {1U, 2U, 3U});
  auto const range = Vec(source.begin(), source.end());
  check_values(range, {1U, 2U, 3U});
  auto const list = Vec{make<T>(4U), make<T>(5U)};
  check_values(list, {4U, 5U});

  auto v = make_vector<Vec>({6U});
  v = source;
  check_values(v, {1U, 2U, 3U});
  auto moved = Vec{std::move(v)};
  check_values(moved, {1U, 2U, 3U});
  auto target = make_vector<Vec>({7U, 8U});
  target = std::move(moved);
  check_values(target, {1U, 2U, 3U});
  target = Vec{};
  CHECK(target.empty());
}

template <typename Vec>
void check_insert_and_erase() {
  using T = typename Vec::value_type;
  auto v = make_vector<Vec>({1U, 2U, 3U, 4U});
  v.insert(v.begin(), v.back());  // an element of the vector that grows
  check_values(v, {4U, 1U, 2U, 3U, 4U});
  v.insert(v.begin() + 1, 4U, make<T>(7U));
  check_values(v, {4U, 7U, 7U, 7U, 7U, 1U, 2U, 3U, 4U});
  auto const more = make_vector<Vec>({5U, 6U, 5U, 6U, 5U, 6U, 5U, 6U});
  v.insert(v.begin() + 1, more.begin(), more.end());
  check_values(
      v, {4U, 5U, 6U, 5U, 6U, 5U, 6U, 5U, 6U, 7U, 7U, 7U, 7U, 1U, 2U, 3U, 4U});
  v.erase(v.begin() + 1, v.begin() + 13);
  v.erase(v.begin());
  v.pop_back();
  check_values(v, {1U, 2U, 3U});
  v.clear();
  v.push_back(make<T>(8U));
  check_values(v, {8U});
}

template <typename Vec>
void check_vector() {
  CAPTURE(alignof(typename Vec::value_type));
  check_growing<Vec>();
  check_new_memory<Vec>();
  check_copy_and_move<Vec>();
  check_insert_and_erase<Vec>();
}

// Cannot be copied if it is negative.
struct alignas(64) throws_if_negative {
  explicit throws_if_negative(int const i) : i_{i} {}
  throws_if_negative(throws_if_negative const& o) : i_{o.i_} {
    if (i_ < 0) {
      throw std::runtime_error{"negative"};
    }
  }
  throws_if_negative& operator=(throws_if_negative const&) = default;
  int i_;
};

template <template <typename> typename Vector>
void check_vectors() {
  // The largest one that malloc() is used for, and larger ones.
  check_vector<Vector<block<alignof(std::max_align_t)>>>();
  check_vector<Vector<block<32U>>>();
  check_vector<Vector<block<64U>>>();
  check_vector<Vector<block<4096U>>>();
  check_vector<Vector<record>>();
}

template <typename T>
using offset_vector_map = data::vector_map<cista::strong<std::uint32_t, T>, T>;

template <typename Map>
void check_hash_map() {
  using T = typename Map::mapped_type;

  auto maps = std::array<Map, 4U>{};
  for (auto& m : maps) {
    for (auto i = 0U; i != 100U; ++i) {
      m.emplace(i, make<T>(i));
    }
    for (auto i = 0U; i != 100U; i += 2U) {
      m.erase(i);
    }
    for (auto i = 100U; i != 150U; ++i) {
      m[i] = make<T>(i);
    }
  }
  auto const copy = maps[0U];
  maps[1U] = maps[0U];
  maps[2U] = std::move(maps[0U]);
  for (Map const* m : std::initializer_list<Map const*>{&copy, &maps[1U],
                                                        &maps[2U], &maps[3U]}) {
    REQUIRE(m->size() == 100U);
    for (auto i = 1U; i != 150U; i += i < 99U ? 2U : 1U) {
      CAPTURE(i);
      REQUIRE(is_value(m->at(i), i));
    }
  }
}

}  // namespace large_alignment_test

TEST_CASE("large alignment: cista::offset::vector") {
  large_alignment_test::check_vectors<data::vector>();
}

TEST_CASE("large alignment: cista::raw::vector") {
  large_alignment_test::check_vectors<cista::raw::vector>();
}

TEST_CASE("large alignment: indexed vectors and vector maps") {
  using namespace large_alignment_test;
  check_vector<data::indexed_vector<block<64U>>>();
  check_vector<cista::raw::indexed_vector<record>>();
  check_vector<offset_vector_map<block<64U>>>();
}

TEST_CASE("large alignment: a constructor throws while a vector grows") {
  using large_alignment_test::throws_if_negative;
  auto v = data::vector<throws_if_negative>{};
  auto const invalid = throws_if_negative{-1};
  for (auto i = 0; i != 20; ++i) {
    CHECK_THROWS_AS(v.push_back(invalid), std::runtime_error);
    v.emplace_back(i);
    REQUIRE(v.size() == static_cast<unsigned>(i) + 1U);
    CHECK(v.back().i_ == i);
    CHECK(v.front().i_ == 0);
  }
}

TEST_CASE("large alignment: hash tables") {
  using namespace large_alignment_test;
  check_hash_map<data::hash_map<std::uint32_t, block<64U>>>();
  check_hash_map<data::hash_map<std::uint32_t, record>>();
  check_hash_map<cista::raw::hash_map<std::uint32_t, block<4096U>>>();

  auto set = data::hash_set<block<64U>>{};
  for (auto i = 0U; i != 100U; ++i) {
    set.insert(make<block<64U>>(i));
  }
  for (auto i = 0U; i != 100U; ++i) {
    auto const it = set.find(make<block<64U>>(i));
    REQUIRE(it != set.end());
    CHECK(is_value(*it, i));
  }
}

TEST_CASE("large alignment: containers that consist of vectors") {
  using namespace large_alignment_test;
  using block_t = block<64U>;

  auto nested = data::vector<data::vector<block_t>>{};
  auto vecvec = data::vecvec<std::uint32_t, block_t>{};
  auto multimap = data::mutable_fws_multimap<std::uint32_t, block_t>{};
  auto fws = data::fws_multimap<std::uint32_t, block_t>{};
  for (auto i = 0U; i != 40U; ++i) {
    nested.emplace_back(make_vector<data::vector<block_t>>({i, i + 1U}));
    vecvec.emplace_back(nested.back());
    for (auto const& x : nested.back()) {
      multimap[i % 7U].push_back(x);
      fws.push_back(x);
    }
    fws.finish_key();
  }
  fws.finish_map();

  auto const check = [](auto const& values, std::uint32_t const first) {
    auto i = first;
    for (auto const& x : values) {
      CHECK(is_value(x, i));
      ++i;
    }
    CHECK(i == first + 2U);
  };
  for (auto i = 0U; i != 40U; ++i) {
    CAPTURE(i);
    check(nested[i], i);
    check(vecvec[i], i);
    check(fws[i], i);
  }
  for (auto i = 0U; i != 7U; ++i) {
    auto j = 0U;
    for (auto const& x : multimap[i]) {
      CHECK(is_value(x, i + j / 2U * 7U + j % 2U));
      ++j;
    }
    CHECK(j == (i < 5U ? 12U : 10U));
  }
}

TEST_CASE("large alignment: free_self_allocated") {
  using namespace large_alignment_test;

  struct content {
    data::vector<block<64U>> blocks_;
    data::vector<record> records_;
    data::vector<data::vector<record>> nested_;
    data::hash_map<std::uint32_t, record> map_;
    data::hash_set<block<32U>> set_;
    data::unique_ptr<record> ptr_;
  };
  auto x = content{};
  for (auto i = 0U; i != 20U; ++i) {
    x.blocks_.push_back(make<block<64U>>(i));
    x.records_.push_back(make<record>(i));
    x.nested_.push_back(x.records_);
    x.map_.emplace(i, make<record>(i));
    x.set_.insert(make<block<32U>>(i));
  }
  x.ptr_ = data::make_unique<record>(make<record>(1U));
  CHECK(is_value(*x.ptr_, 1U));

  // valgrind and the address sanitizer notice what is not freed, or twice.
  cista::free_self_allocated(&x);
  CHECK(x.blocks_.data() == nullptr);
  CHECK(x.records_.data() == nullptr);
  CHECK(x.nested_.data() == nullptr);
  CHECK(x.map_.capacity() == 0U);
  CHECK(x.set_.capacity() == 0U);
  CHECK(x.ptr_ == nullptr);

  x.blocks_.push_back(make<block<64U>>(2U));
  check_values(x.blocks_, {2U});
}

// What is saved does not depend on where the elements are in the object.
TEST_CASE("large alignment: save to a file, load and change") {
  using namespace large_alignment_test;
  using vector_t = data::vector<block<64U>>;
  constexpr auto const FILENAME = "large_alignment.bin";
  constexpr auto const kStart = alignof(block<64U>);
  static_assert(sizeof(vector_t) < kStart);

  auto const v = make_vector<vector_t>({1U, 2U, 3U});
  {
    auto f = cista::file{FILENAME, "w+"};
    cista::serialize(f, v);
  }
  {
    auto const b = cista::file{FILENAME, "r"}.content();
    REQUIRE(b.size() == kStart + 3U * sizeof(block<64U>));
    for (auto i = sizeof(vector_t); i != kStart; ++i) {
      CAPTURE(i);
      CHECK(b[i] == 0U);
    }
    CHECK(std::memcmp(&b[kStart], v.data(), 3U * sizeof(block<64U>)) == 0);
  }
  {
    auto m = cista::mmap{FILENAME, cista::mmap::protection::COPY_ON_WRITE};
    auto* const loaded =
        cista::deserialize<vector_t>(m.data(), m.data() + m.size());
    check_values(*loaded, {1U, 2U, 3U});

    // Leaves the memory of the file, which must not be freed.
    auto const* const in_file = loaded->data();
    loaded->push_back(make<block<64U>>(4U));
    CHECK(loaded->data() != in_file);
    check_values(*loaded, {1U, 2U, 3U, 4U});
    loaded->deallocate();
    CHECK(loaded->data() == nullptr);
  }
  CHECK(std::remove(FILENAME) == 0);
}
