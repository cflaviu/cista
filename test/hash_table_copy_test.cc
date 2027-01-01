// Copies of hash tables, tables with space for more entries, and tables that
// change for a long time.

#include <cstdint>
#include <algorithm>
#include <limits>
#include <memory>
#include <new>
#include <random>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

#include "doctest.h"

#ifdef SINGLE_HEADER
#include "cista.h"
#else
#include "cista/containers.h"
#include "cista/serialization.h"
#endif

namespace data = cista::offset;

namespace hash_table_copy_test {

struct number {
  std::uint32_t a_, b_;
};

// What a value owns (or points to) has to be copied as an object, not as bytes.
struct owner {
  data::string text_;
  data::vector<data::string> texts_;
  data::ptr<std::uint32_t const> target_;
};

std::uint32_t const target = 7U;

std::string text(std::uint32_t const i) {
  return std::to_string(i) +
         (i % 2U == 0U ? "" : " is too long for a short string");
}

template <typename T>
T make(std::uint32_t const i) {
  if constexpr (std::is_same_v<T, number>) {
    return number{i, i + 1U};
  } else if constexpr (std::is_same_v<T, data::string>) {
    return data::string{text(i)};
  } else {
    auto x = owner{};
    x.text_ = data::string{text(i)};
    x.texts_.emplace_back(text(i + 1U));
    x.target_ = &target;
    return x;
  }
}

bool is_value(number const& x, std::uint32_t const i) {
  return x.a_ == i && x.b_ == i + 1U;
}
bool is_value(data::string const& x, std::uint32_t const i) {
  return x == text(i);
}
bool is_value(owner const& x, std::uint32_t const i) {
  return x.text_ == text(i) && x.texts_.size() == 1U &&
         x.texts_[0U] == text(i + 1U) && x.target_ == &target;
}

template <typename Key, typename Value>
struct checker {
  using map = data::hash_map<Key, Value>;

  static Key key(std::uint32_t const i) {
    if constexpr (std::is_integral_v<Key>) {
      return i;
    } else {
      return Key{text(i)};
    }
  }

  // The entries [from, to), and nothing else.
  static bool has_entries(map const& m, std::uint32_t const from,
                          std::uint32_t const to) {
    auto n = 0U;
    for (auto const& e : m) {
      (void)e;
      ++n;
    }
    if (n != to - from || m.size() != n || m.empty() != (n == 0U)) {
      return false;
    }
    for (auto i = from; i != to; ++i) {
      auto const it = m.find(key(i));
      if (it == m.end() || !is_value(it->second, i)) {
        return false;
      }
    }
    return m.find(key(to)) == m.end();
  }

  static void insert(map& m, std::uint32_t const from, std::uint32_t const to) {
    for (auto i = from; i != to; ++i) {
      CHECK(m.emplace(key(i), make<Value>(i)).second);
    }
  }

  static void erase(map& m, std::uint32_t const from, std::uint32_t const to) {
    for (auto i = from; i != to; ++i) {
      CHECK(m.erase(key(i)) == 1U);
    }
  }

  // Neither of two tables changes the other one.
  static void check_copy(map const& original, std::uint32_t const from,
                         std::uint32_t const to) {
    auto copy = original;
    REQUIRE(has_entries(copy, from, to));
    if constexpr (std::is_same_v<Value, data::string>) {
      CHECK(copy == original);
    }

    auto smaller = copy;
    insert(copy, to, to + 20U);
    erase(smaller, from, to);
    CHECK(has_entries(copy, from, to + 20U));
    CHECK(has_entries(smaller, 0U, 0U));
    CHECK(has_entries(original, from, to));

    auto assigned = map{};
    insert(assigned, to, to + 5U);
    assigned = original;
    CHECK(has_entries(assigned, from, to));
    insert(assigned, to, to + 20U);
    CHECK(has_entries(assigned, from, to + 20U));

    // A table with less space would have to grow for these entries. A larger
    // one costs memory, also in every buffer.
    auto filled = map{};
    insert(filled, from, to);
    CHECK(map{original}.capacity() == filled.capacity());
  }

  // Inserts entries until there are n. None of them moves.
  static void check_reserved(map& m, std::uint32_t const from,
                             std::uint32_t const to, std::uint32_t const n) {
    REQUIRE(has_entries(m, from, to));
    auto const* const first = from == to ? nullptr : &*m.find(key(from));
    auto const capacity = m.capacity();
    insert(m, to, from + n);
    CHECK(m.capacity() == capacity);
    CHECK((from == to || &*m.find(key(from)) == first));
    CHECK(has_entries(m, from, from + n));

    // The target of an owner is not a part of the table.
    if constexpr (!std::is_same_v<Value, owner>) {
      auto buf = cista::serialize(m);
      CHECK(has_entries(*cista::deserialize<map>(buf), from, from + n));
    }
    insert(m, from + n, from + 2U * n + 1U);
    CHECK(has_entries(m, from, from + 2U * n + 1U));
  }

  static void check_reserve() {
    for (auto const n :
         {0U, 1U, 2U, 3U, 4U, 6U, 7U, 8U, 14U, 15U, 28U, 29U, 56U, 57U, 200U}) {
      CAPTURE(n);
      auto filled = map{};
      insert(filled, 0U, n);

      // As large as a table that has grown to n entries.
      for (auto const n_before : {0U, 1U, 3U, 7U, 50U}) {
        CAPTURE(n_before);
        if (n_before > n) {
          continue;
        }
        auto m = map{};
        insert(m, 0U, n_before);
        m.reserve(n);
        CHECK(m.capacity() == filled.capacity());
        m.reserve(n_before);
        m.reserve(0U);
        CHECK(m.capacity() == filled.capacity());
        check_reserved(m, 0U, n_before, n);
      }

      // Deleted slots do not count as space for new entries, and the table does
      // not grow because of them.
      for (auto const n_left : {0U, 1U, 5U}) {
        CAPTURE(n_left);
        if (n_left > n) {
          continue;
        }
        auto m = map{};
        insert(m, 0U, n);
        erase(m, 0U, n - n_left);
        m.reserve(n);
        CHECK(m.capacity() == filled.capacity());
        check_reserved(m, n - n_left, n, n);
      }
    }
  }

  static void check_copies() {
    for (auto const n : {0U, 1U, 2U, 6U, 7U, 8U, 14U, 15U, 28U, 29U, 100U}) {
      CAPTURE(n);
      auto m = map{};
      insert(m, 0U, n);
      check_copy(m, 0U, n);

      // Most slots are free or deleted after that.
      insert(m, n, n + 200U);
      erase(m, 0U, n + 190U);
      check_copy(m, n + 190U, n + 200U);
      erase(m, n + 190U, n + 200U);
      check_copy(m, 0U, 0U);
    }
  }
};

// Hashes a number, and counts how often it does.
struct counting_hash {
  std::size_t operator()(std::uint32_t const x) const {
    ++count;
    return cista::hashing<std::uint32_t>{}(x);
  }
  static unsigned count;
};
unsigned counting_hash::count = 0U;

// The copy constructor throws an exception when there are max_alive of them.
struct fragile {
  explicit fragile(std::uint32_t const x) : x_{std::make_unique<int>(x)} {
    ++alive;
  }
  fragile(fragile const& o) : x_{std::make_unique<int>(*o.x_)} {
    if (alive == max_alive) {
      throw std::runtime_error{"too many"};
    }
    ++alive;
  }
  fragile(fragile&& o) noexcept : x_{std::move(o.x_)} { ++alive; }
  fragile& operator=(fragile const&) = delete;
  fragile& operator=(fragile&&) = delete;
  ~fragile() { --alive; }

  std::unique_ptr<int> x_;
  static unsigned alive, max_alive;
};
unsigned fragile::alive = 0U;
unsigned fragile::max_alive = 0U;

struct with_pointers {
  data::vector<data::unique_ptr<std::uint32_t>> targets_;
  data::hash_set<data::ptr<std::uint32_t>> set_;
  data::hash_map<data::ptr<std::uint32_t>, std::uint32_t> map_;
};

}  // namespace hash_table_copy_test

using namespace hash_table_copy_test;

TEST_CASE("hash_map copy: same entries, same size, independent") {
  checker<std::uint32_t, number>::check_copies();
  checker<std::uint32_t, data::string>::check_copies();
  checker<data::string, number>::check_copies();
  checker<data::string, owner>::check_copies();
}

TEST_CASE("hash_map reserve: entries do not move, no space is wasted") {
  checker<std::uint32_t, number>::check_reserve();
  checker<std::uint32_t, data::string>::check_reserve();
  checker<data::string, owner>::check_reserve();
}

TEST_CASE("hash_map reserve: more than there is memory") {
  using check = checker<data::string, data::string>;
  auto m = check::map{};
  check::insert(m, 0U, 20U);
  for (auto const shift : {1U, 2U, 3U, 4U}) {
    auto const n = std::numeric_limits<check::map::size_type>::max() >> shift;
    CHECK_THROWS_AS(m.reserve(n), std::bad_alloc);
    CHECK_THROWS_AS(m.reserve(n + 1U), std::bad_alloc);
  }
  CHECK_THROWS_AS(m.reserve(std::numeric_limits<check::map::size_type>::max()),
                  std::bad_alloc);

  // Nothing has changed.
  CHECK(check::has_entries(m, 0U, 20U));
  check::insert(m, 20U, 50U);
  CHECK(check::has_entries(m, 0U, 50U));
}

TEST_CASE("hash_map reserve: a deserialized map") {
  using check = checker<data::string, data::string>;
  auto m = check::map{};
  check::insert(m, 0U, 300U);
  check::erase(m, 0U, 290U);
  auto buf = cista::serialize(m);
  auto& loaded = *cista::deserialize<check::map>(buf);
  loaded.reserve(300U);
  check::insert(loaded, 300U, 590U);
  CHECK(check::has_entries(loaded, 290U, 590U));
  check::insert(loaded, 590U, 1'000U);
  CHECK(check::has_entries(loaded, 290U, 1'000U));
  loaded.clear();
}

TEST_CASE("hash_map copy: a deserialized map") {
  using check = checker<data::string, data::string>;
  auto copy = check::map{};
  {
    auto m = check::map{};
    check::insert(m, 0U, 300U);
    check::erase(m, 0U, 100U);
    auto buf = cista::serialize(m);
    copy = *cista::deserialize<check::map>(buf);
    std::fill(buf.begin(), buf.end(), std::uint8_t{0xFFU});
  }
  CHECK(check::has_entries(copy, 100U, 300U));
  check::insert(copy, 300U, 400U);
  CHECK(check::has_entries(copy, 100U, 400U));

  auto buf = cista::serialize(copy);
  CHECK(check::has_entries(*cista::deserialize<check::map>(buf), 100U, 400U));
}

// Without deleted slots, every entry stays where it is: nothing is hashed, and
// the copy is saved with the same bytes.
TEST_CASE("hash_map copy: entries stay in their slots") {
  constexpr auto const mode = cista::mode::ZERO_PADDING;
  for (auto const n : {1U, 3U, 6U, 7U, 14U, 15U, 100U, 1'000U}) {
    CAPTURE(n);
    auto numbers =
        data::hash_map<std::uint32_t, std::uint32_t, counting_hash>{};
    auto strings = data::hash_map<data::string, data::string>{};
    for (auto i = 0U; i != n; ++i) {
      numbers.emplace(i, i + 1U);
      strings.emplace(data::string{text(i)}, data::string{text(i + 1U)});
    }

    counting_hash::count = 0U;
    auto const copy = numbers;
    CHECK(counting_hash::count == 0U);
    CHECK(copy.growth_left_ == numbers.growth_left_);
    CHECK(cista::serialize<mode>(copy) == cista::serialize<mode>(numbers));
    CHECK(copy == numbers);

    auto const strings_copy = strings;
    CHECK(cista::serialize<mode>(strings_copy) ==
          cista::serialize<mode>(strings));
    CHECK(strings_copy == strings);

    // A table that is too large, and one with deleted slots.
    auto large = decltype(numbers){};
    large.reserve(5U * n);
    for (auto i = 0U; i != 4U * n; ++i) {
      large.emplace(i, i + 1U);
    }
    for (auto i = n; i != 4U * n; ++i) {
      large.erase(i);
    }
    auto const small = large;
    CHECK(small.capacity() == numbers.capacity());
    CHECK(small.growth_left_ == numbers.growth_left_);
    CHECK(small == numbers);
  }
}

// Pointers are hashed by their address, which changes when they are loaded. The
// loaded table does not find them any more, but a copy does.
TEST_CASE("hash_map copy: a deserialized map with pointers as keys") {
  constexpr auto const n = 200U;
  auto const buf = [&] {
    auto x = with_pointers{};
    for (auto i = 0U; i != n; ++i) {
      x.targets_.emplace_back(data::make_unique<std::uint32_t>(i));
      x.set_.emplace(x.targets_.back().get());
      x.map_.emplace(data::ptr<std::uint32_t>{x.targets_.back().get()}, i);
    }
    return cista::serialize(x);
  }();

  // At two addresses, so that they are different from the original ones.
  for (auto const offset : {0U, 4096U}) {
    auto memory = cista::byte_buf(buf.size() + offset);
    std::copy(begin(buf), end(buf), begin(memory) + offset);
    auto const& x = *cista::deserialize<with_pointers>(
        memory.data() + offset, memory.data() + memory.size());
    auto const set = x.set_;
    auto const map = x.map_;
    CHECK(set.size() == n);
    for (auto i = 0U; i != n; ++i) {
      auto const ptr = data::ptr<std::uint32_t>{
          const_cast<std::uint32_t*>(x.targets_[i].get())};
      CHECK(set.find(ptr) != set.end());
      REQUIRE(map.find(ptr) != map.end());
      CHECK(map.at(ptr) == i);
    }
  }
}

// The entries that have been copied already are destroyed (checked by the
// counter), and no memory is lost (checked by the address sanitizer).
TEST_CASE("hash_map copy: the constructor of an entry throws an exception") {
  using map = data::hash_map<std::uint32_t, fragile>;
  constexpr auto const n = 20U;
  for (auto const n_erased : {0U, 5U}) {
    CAPTURE(n_erased);
    auto original = map{};
    for (auto i = 0U; i != n + n_erased; ++i) {
      original.emplace(i, fragile{i});
    }
    for (auto i = n; i != n + n_erased; ++i) {
      original.erase(i);
    }
    REQUIRE(fragile::alive == n);

    for (auto const n_copies : {0U, 1U, 7U, 8U, 19U}) {
      CAPTURE(n_copies);
      auto assigned = map{};
      assigned.emplace(1'000U, fragile{1'000U});
      fragile::max_alive = n + 1U + n_copies;
      CHECK_THROWS_AS(map{original}, std::runtime_error);
      CHECK(fragile::alive == n + 1U);
      CHECK_THROWS_AS(assigned = original, std::runtime_error);
      CHECK(fragile::alive == n + 1U);
      REQUIRE(assigned.find(1'000U) != assigned.end());
      fragile::max_alive = 0U;
    }

    CHECK(map{original}.size() == n);
    CHECK(fragile::alive == n);
    for (auto i = 0U; i != n; ++i) {
      CHECK(*original.at(i).x_ == static_cast<int>(i));
    }
  }
  CHECK(fragile::alive == 0U);
}

// Entries come and go, but never more than 200 at once. The table must not grow
// with the number of changes.
TEST_CASE("hash_map: many changes") {
  using check = checker<data::string, std::uint32_t>;
  auto m = check::map{};
  auto expected = std::unordered_map<std::string, std::uint32_t>{};
  auto gen = std::mt19937{1U};
  for (auto i = 0U; i != 50'000U; ++i) {
    auto const key = text(static_cast<std::uint32_t>(gen()) % 200U);
    if (gen() % 2U == 0U) {
      CHECK(m.emplace(data::string{key}, i).second ==
            expected.emplace(key, i).second);
    } else {
      CHECK(m.erase(data::string{key}) == expected.erase(key));
    }
    if (i % 1'000U == 0U) {
      REQUIRE(m.size() == expected.size());
      for (auto const& [k, v] : expected) {
        auto const it = m.find(data::string{k});
        REQUIRE(it != m.end());
        CHECK(it->second == v);
      }
      CHECK(m.capacity() <= 1023U);
    }
  }
}
