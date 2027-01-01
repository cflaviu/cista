#include "doctest.h"

#include <cstddef>
#include <cstdint>
#include <set>
#include <utility>
#include <vector>

#ifdef SINGLE_HEADER
#include "cista.h"
#else
#include "cista/engine/visited_objects.h"
#endif

namespace {

struct alignas(16) wide {
  char c_[16];
};

// Adds to the structure and to a plain std::set: both have to agree.
struct checked_visits {
  checked_visits(std::intptr_t const from, std::size_t const size)
      : visited_{from, size} {}

  template <typename Type>
  bool add(std::uintptr_t const address) {
    auto const is_new =
        expected_.emplace(&cista::detail::type_id_v<Type>, address).second;
    return visited_.add<Type>(reinterpret_cast<void const*>(address)) == is_new;
  }

  cista::detail::visited_objects visited_;
  std::set<std::pair<void const*, std::uintptr_t>> expected_;
};

struct random_numbers {
  std::uint32_t operator()(std::size_t const limit) {
    state_ = state_ * 6364136223846793005ULL + 1442695040888963407ULL;
    return static_cast<std::uint32_t>((state_ >> 33U) % limit);
  }
  std::uint64_t state_{42U};
};

// No address is ever read, so the buffer does not have to exist.
constexpr auto const kFrom = std::uintptr_t{0x10000U};

}  // namespace

TEST_CASE("visited objects agree with a set of pairs") {
  // From "always bits" to "always the set", and with an unknown end.
  for (auto const size :
       {std::size_t{0U}, std::size_t{1U}, std::size_t{63U}, std::size_t{64U},
        std::size_t{65U}, std::size_t{1000U}, std::size_t{100'000U},
        std::size_t{10'000'000U}}) {
    // A buffer does not have to be aligned.
    for (auto const shift : {0U, 1U, 8U}) {
      CAPTURE(size);
      CAPTURE(shift);

      auto const from = kFrom + shift;
      auto v = checked_visits{static_cast<std::intptr_t>(from), size};
      auto rand = random_numbers{};
      auto n_wrong = 0U;
      for (auto i = 0U; i != 6'000U; ++i) {
        // Also in front of the buffer and behind it, aligned or not.
        auto const address = from - 64U + rand(size + 128U);
        auto const near_end = from + size - 8U + rand(16U);
        n_wrong += v.add<std::uint64_t>(address) ? 0U : 1U;
        n_wrong +=
            v.add<std::uint64_t>(address & ~std::uintptr_t{7U}) ? 0U : 1U;
        n_wrong += v.add<std::uint64_t*>(address) ? 0U : 1U;
        n_wrong += v.add<wide>(address & ~std::uintptr_t{15U}) ? 0U : 1U;
        n_wrong += v.add<char>(address) ? 0U : 1U;
        n_wrong += v.add<char>(near_end) ? 0U : 1U;
      }
      CHECK(n_wrong == 0U);
    }
  }
}

TEST_CASE("visited objects: each one is new once, also when the bits begin") {
  constexpr auto const kSize = std::size_t{1'000'000U};
  constexpr auto const kObjects = kSize / sizeof(std::uint64_t);

  auto v =
      cista::detail::visited_objects{static_cast<std::intptr_t>(kFrom), kSize};
  auto const add = [&](std::size_t const i) {
    return v.add<std::uint64_t>(
        reinterpret_cast<void const*>(kFrom + i * sizeof(std::uint64_t)));
  };

  auto n_new = std::size_t{0U};
  auto n_known = std::size_t{0U};
  for (auto i = std::size_t{0U}; i != kObjects; ++i) {
    n_new += add(i) ? 1U : 0U;
    n_known += add(i) ? 0U : 1U;
    n_known += add(i / 2U) ? 0U : 1U;
    n_known += add(0U) ? 0U : 1U;
  }
  CHECK(n_new == kObjects);
  CHECK(n_known == 3U * kObjects);

  // The same addresses are new for another type.
  CHECK(v.add<double>(reinterpret_cast<void const*>(kFrom)));
  CHECK(!v.add<double>(reinterpret_cast<void const*>(kFrom)));
}

TEST_CASE("visited objects: a rare type next to a frequent one") {
  constexpr auto const kSize = std::size_t{1'000'000U};

  auto v = checked_visits{static_cast<std::intptr_t>(kFrom), kSize};
  auto n_wrong = 0U;
  for (auto i = std::size_t{0U}; i != kSize / 8U; ++i) {
    auto const address = kFrom + i * 8U;
    n_wrong += v.add<std::uint64_t>(address) ? 0U : 1U;
    if (i % 5'000U == 0U) {
      n_wrong += v.add<double>(address) ? 0U : 1U;
      n_wrong += v.add<double>(address) ? 0U : 1U;
      n_wrong += v.add<double>(kFrom) ? 0U : 1U;
    }
  }
  CHECK(n_wrong == 0U);
}
