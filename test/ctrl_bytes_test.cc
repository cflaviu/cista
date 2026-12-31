// The functions that read eight control bytes of a hash table at once do the
// same as a loop over the bytes.

#include <cstdint>
#include <algorithm>
#include <random>
#include <vector>

#include "doctest.h"

#ifdef SINGLE_HEADER
#include "cista.h"
#else
#include "cista/containers/hash_set.h"
#include "cista/engine/ctrl_bytes.h"
#include "cista/serialization.h"
#endif

namespace {

using bytes = std::vector<std::uint8_t>;

constexpr auto const kEmpty = std::uint8_t{0x80U};
constexpr auto const kDeleted = std::uint8_t{0xFEU};
constexpr auto const kEnd = std::uint8_t{0xFFU};

// The control bytes of a table with these slots.
bytes make_table(bytes const& slots) {
  auto b = slots;
  b.push_back(kEnd);
  for (auto i = 0U; i != 8U; ++i) {
    b.push_back(i < slots.size() ? slots[i] : kEmpty);
  }
  return b;
}

bytes make_slots(std::size_t const n, std::mt19937& rng) {
  auto slots = bytes(n);
  for (auto& x : slots) {
    auto const kind = rng() % 4U;
    x = kind == 0U
            ? kEmpty
            : (kind == 1U ? kDeleted : static_cast<std::uint8_t>(rng() % 128U));
  }
  return slots;
}

std::size_t count_full(bytes const& slots) {
  return static_cast<std::size_t>(
      std::count_if(begin(slots), end(slots),
                    [](std::uint8_t const x) { return x < 0x80U; }));
}

void check_counts(bytes const& slots) {
  auto const table = make_table(slots);
  auto const n = cista::detail::count_ctrl_bytes(table.data(), slots.size());
  REQUIRE(n.valid_);
  CHECK(n.full_ == count_full(slots));
  CHECK(n.empty_ ==
        static_cast<std::size_t>(std::count(begin(slots), end(slots), kEmpty)));
}

template <bool Reload>
std::vector<std::size_t> visited(bytes const& table, std::size_t const n) {
  auto v = std::vector<std::size_t>{};
  cista::detail::for_each_full<Reload>(
      table.data(), n, [&](std::size_t const i) { v.push_back(i); });
  return v;
}

}  // namespace

TEST_CASE("control bytes: the constants are the ones of the table") {
  using table = cista::offset::hash_set<int>;
  CHECK(static_cast<std::uint8_t>(table::EMPTY) == kEmpty);
  CHECK(static_cast<std::uint8_t>(table::DELETED) == kDeleted);
  CHECK(static_cast<std::uint8_t>(table::END) == kEnd);
  CHECK(table::WIDTH == 8U);
}

TEST_CASE("control bytes: count") {
  auto rng = std::mt19937{1U};
  for (auto n = std::size_t{15U}; n < 20000U; n = 2U * n + 1U) {
    for (auto i = 0U; i != 10U; ++i) {
      check_counts(make_slots(n, rng));
    }
    // The largest numbers for the counters.
    for (auto const x :
         {std::uint8_t{0U}, std::uint8_t{127U}, kEmpty, kDeleted}) {
      check_counts(bytes(n, x));
    }
  }
}

TEST_CASE("control bytes: every value at every position") {
  auto rng = std::mt19937{2U};
  auto const slots = make_slots(31U, rng);
  for (auto pos = 0U; pos != slots.size(); ++pos) {
    for (auto x = 0U; x != 256U; ++x) {
      auto changed = slots;
      changed[pos] = static_cast<std::uint8_t>(x);
      auto const is_valid = x < 0x80U || x == kEmpty || x == kDeleted;
      auto const table = make_table(changed);
      auto const n =
          cista::detail::count_ctrl_bytes(table.data(), changed.size());
      REQUIRE(n.valid_ == is_valid);
      if (is_valid) {
        CHECK(n.full_ == count_full(changed));
      }
    }
  }
}

TEST_CASE("control bytes: wrong bytes behind the slots") {
  auto rng = std::mt19937{3U};
  auto const slots = make_slots(63U, rng);
  auto const table = make_table(slots);
  for (auto pos = slots.size(); pos != table.size(); ++pos) {
    for (auto x = 0U; x != 256U; ++x) {
      auto changed = table;
      changed[pos] = static_cast<std::uint8_t>(x);
      CHECK(cista::detail::count_ctrl_bytes(changed.data(), slots.size())
                .valid_ == (x == table[pos]));
    }
  }

  // Small tables are left to the caller, and so are sizes that no table has.
  for (auto const n : {0U, 1U, 3U, 7U, 14U, 16U, 22U, 24U, 62U, 64U}) {
    auto const small = make_table(bytes(n, kEmpty));
    CHECK(!cista::detail::count_ctrl_bytes(small.data(), n).valid_);
  }
}

TEST_CASE("control bytes: visit the slots in use") {
  auto rng = std::mt19937{4U};
  for (auto n = std::size_t{0U}; n < 2000U; n = 2U * n + 1U) {
    for (auto i = 0U; i != 20U; ++i) {
      auto const slots = make_slots(n, rng);
      auto const table = make_table(slots);
      auto expected = std::vector<std::size_t>{};
      for (auto k = std::size_t{0U}; k != n; ++k) {
        if (slots[k] < 0x80U) {
          expected.push_back(k);
        }
      }
      CHECK(visited<false>(table, n) == expected);
      CHECK(visited<true>(table, n) == expected);
    }
  }
}

TEST_CASE("control bytes: a visit changes the bytes behind") {
  auto rng = std::mt19937{5U};
  for (auto n = std::size_t{1U}; n < 200U; n = 2U * n + 1U) {
    for (auto i = 0U; i != 50U; ++i) {
      auto const change = [&, seed = rng()](bytes& b, std::size_t const k) {
        auto r = std::mt19937{static_cast<unsigned>(seed + k)};
        b[r() % b.size()] = static_cast<std::uint8_t>(r());
      };

      auto a = make_table(make_slots(n, rng));
      auto b = a;
      auto expected = std::vector<std::size_t>{};
      for (auto k = std::size_t{0U}; k != n; ++k) {
        if (a[k] < 0x80U) {
          expected.push_back(k);
          change(a, k);
        }
      }

      auto v = std::vector<std::size_t>{};
      cista::detail::for_each_full<true>(b.data(), n, [&](std::size_t const k) {
        v.push_back(k);
        change(b, k);
      });
      CHECK(v == expected);
      CHECK(a == b);
    }
  }
}

TEST_CASE("control bytes: a table with a wrong one is not loaded") {
  using table = cista::offset::hash_set<std::uint32_t>;
  auto set = table{};
  for (auto i = 0U; i != 100U; ++i) {
    set.emplace(i * 7U);
  }
  auto saved = cista::serialize(set);
  REQUIRE(cista::deserialize<table>(saved)->size() == 100U);

  // The same kind of byte: only the hash in it is different.
  auto const is_same = [](std::uint8_t const a, std::uint8_t const b) {
    return a == b || (a < 0x80U && b < 0x80U);
  };
  saved = cista::serialize(set);
  auto const end = static_cast<std::size_t>(saved.size() - 9U);
  REQUIRE(saved[end] == kEnd);
  for (auto pos = end - set.capacity_; pos != saved.size(); ++pos) {
    for (auto const x : {std::uint8_t{1U}, kEmpty, std::uint8_t{0x81U},
                         std::uint8_t{0xFDU}, kDeleted, kEnd}) {
      if (!is_same(saved[pos], x)) {
        auto changed = saved;
        changed[pos] = x;
        CHECK_THROWS_AS(cista::deserialize<table>(changed),
                        cista::cista_exception);
      }
    }
  }
}
