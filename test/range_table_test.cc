#include "doctest.h"

#include <cstddef>
#include <cstdint>
#include <iterator>
#include <map>
#include <optional>
#include <random>
#include <utility>
#include <vector>

#ifdef SINGLE_HEADER
#include "cista.h"
#else
#include "cista/engine/range_table.h"
#endif

namespace {

// Adds to the table and to a plain std::map: both have to agree.
struct checked_ranges {
  void add(std::uintptr_t const from, std::size_t const size) {
    auto const start = static_cast<cista::offset_t>(++n_added_ * 1'000'000U);
    table_.emplace(reinterpret_cast<void const*>(from),
                   cista::vector_range{start, size});
    expected_.emplace(from, std::pair{size, start});
  }

  bool agree_on(std::uintptr_t const address) {
    auto expected = std::optional<cista::offset_t>{};
    auto const it = expected_.upper_bound(address);
    if (it != begin(expected_)) {
      auto const& [from, range] = *std::prev(it);
      if (address - from < range.first) {
        expected = range.second + static_cast<cista::offset_t>(address - from);
      }
    }
    return table_.offset_of(reinterpret_cast<void const*>(address)) == expected;
  }

  cista::detail::range_table table_;
  std::map<std::uintptr_t, std::pair<std::size_t, cista::offset_t>> expected_;
  std::size_t n_added_{0U};
};

// No address is ever read, so the vectors do not have to exist.
constexpr auto const kFrom = std::uintptr_t{0x10000U};

}  // namespace

TEST_CASE("range table: agrees with a map") {
  struct scenario {
    unsigned
        descending_;  // of 100 vectors: start anywhere, not behind the last
    unsigned searches_;  // for each vector
    unsigned addresses_;  // few: many vectors have the same address, or overlap
  };
  for (auto const s :
       {scenario{0U, 1U, 1U << 20U}, scenario{5U, 3U, 1U << 20U},
        scenario{50U, 1U, 1U << 20U}, scenario{100U, 0U, 1U << 20U},
        scenario{100U, 2U, 1U << 20U}, scenario{100U, 2U, 500U},
        scenario{30U, 1U, 3000U}}) {
    CAPTURE(s.descending_);
    CAPTURE(s.searches_);
    CAPTURE(s.addresses_);
    auto gen = std::mt19937{s.descending_ + s.searches_};
    auto ranges = checked_ranges{};
    auto last = kFrom;
    auto n_wrong = 0U;
    for (auto i = 0U; i != 3000U; ++i) {
      auto const size = std::size_t{gen() % 64U};  // some are empty
      if (gen() % 100U < s.descending_) {
        ranges.add(kFrom + gen() % s.addresses_, size);
      } else {
        last += gen() % 100U;  // can be the same address again
        ranges.add(last, size);
      }
      for (auto k = 0U; k != s.searches_; ++k) {
        n_wrong += ranges.agree_on(kFrom + gen() % s.addresses_) ? 0U : 1U;
      }
    }
    // Every range: its first and last byte, and the ones next to them.
    for (auto const& [from, range] : ranges.expected_) {
      for (auto const address :
           {from - 1U, from, from + range.first - 1U, from + range.first}) {
        n_wrong += ranges.agree_on(address) ? 0U : 1U;
      }
    }
    CHECK(n_wrong == 0U);
  }
}

TEST_CASE("range table: nothing to find") {
  auto table = cista::detail::range_table{};
  CHECK(!table.offset_of(nullptr).has_value());
  CHECK(!table.offset_of(&table).has_value());
  CHECK(table.empty());
  table.emplace(&table, cista::vector_range{0, 0U});
  CHECK(!table.empty());
  CHECK(!table.offset_of(&table).has_value());
  // The first range stays.
  table.emplace(&table, cista::vector_range{0, sizeof(table)});
  CHECK(!table.offset_of(&table).has_value());
}
