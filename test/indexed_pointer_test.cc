// Pointers to elements of indexed vectors: the elements are not saved one by
// one, so the pointer is found by the range of its vector.

#include <cstdint>
#include <algorithm>
#include <random>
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
using cista::mode;

namespace indexed_pointer_test {

struct item {
  std::uint64_t id_;
  std::uint32_t x_, y_;
};

// Every block has pointers to itself, to the blocks before, and to those behind
// it. So adding vectors and looking for elements alternate.
struct block {
  data::indexed_vector<item> items_;
  data::vector<data::ptr<item>> pointers_;
};

struct saved_again {
  data::indexed_vector<item> items_;
  data::ptr<item> pointer_;
  data::unique_ptr<item> later_;
};

// Another type than cista::buf, so all of its functions are called.
struct called_buf : cista::buf<> {};

template <mode Mode, typename T>
cista::byte_buf save(T const& value) {
  auto called = called_buf{};
  cista::serialize<Mode>(called, value);
  auto const buf = cista::serialize<Mode>(value);
  CHECK(buf == called.buf_);
  return buf;
}

template <mode Mode>
void check_blocks() {
  constexpr auto const n = 60U;
  auto const size_of = [](std::uint32_t const i) { return i % 5U * 3U; };

  auto x = data::vector<block>{};
  x.resize(n);
  for (auto i = 0U; i != n; ++i) {
    for (auto j = 0U; j != size_of(i); ++j) {
      x[i].items_.push_back(item{i, j, 0U});
    }
  }
  // (block, element) of every pointer
  auto expected =
      std::vector<std::vector<std::pair<std::uint32_t, unsigned>>>(n);
  for (auto i = 0U; i != n; ++i) {
    for (auto const other : {i, (i + 1U) % n, (i + n - 1U) % n, i * 7U % n}) {
      for (auto j = 0U; j != size_of(other); ++j) {
        x[i].pointers_.emplace_back(&x[other].items_[j]);
        expected[i].emplace_back(other, j);
      }
      x[i].pointers_.emplace_back(nullptr);
      expected[i].emplace_back(n, 0U);
    }
  }

  auto buf = save<Mode>(x);
  auto const& y = *cista::deserialize<data::vector<block>, Mode>(buf);
  REQUIRE(y.size() == n);
  for (auto i = 0U; i != n; ++i) {
    REQUIRE(y[i].pointers_.size() == expected[i].size());
    for (auto k = 0U; k != expected[i].size(); ++k) {
      auto const [other, j] = expected[i][k];
      auto const* const p = y[i].pointers_[k].get();
      CHECK(p == (other == n ? nullptr : &y[other].items_[j]));
    }
  }
}

// Vector i has the elements [starts[i], starts[i] + kSize) of a common block of
// memory. So they can be saved in any order of their addresses, several of them
// can have the same elements, and they can overlap. Only every step-th block
// has pointers: many vectors can come between two of them.
void check_order(std::vector<unsigned> const& starts, unsigned const step) {
  constexpr auto const kSize = 4U;
  auto const n = static_cast<unsigned>(starts.size());
  auto memory =
      std::vector<item>(*std::max_element(begin(starts), end(starts)) + kSize);

  auto gen = std::mt19937{step};
  auto targets = std::vector<std::vector<unsigned>>(n);
  auto x = data::vector<block>{};
  x.resize(n);
  for (auto i = 0U; i != n; ++i) {
    x[i].items_.el_ = &memory[starts[i]];
    x[i].items_.used_size_ = kSize;
    x[i].items_.allocated_size_ = kSize;
    for (auto k = 0U; k != (i % step == step - 1U ? 20U : 0U); ++k) {
      // One that has been saved already, or any other one.
      auto const other = gen() % (k % 2U == 0U ? i + 1U : n);
      targets[i].push_back(starts[other] + gen() % kSize);
      x[i].pointers_.emplace_back(&memory[targets[i].back()]);
    }
  }

  // Of the first n_saved vectors, the last one that does not start behind the
  // target. Of several with the same elements, the first one counts.
  auto const find = [&](unsigned const n_saved, unsigned const target) {
    auto best = n;
    for (auto i = 0U; i != n_saved; ++i) {
      if (starts[i] <= target && (best == n || starts[i] > starts[best])) {
        best = i;
      }
    }
    return best != n && target < starts[best] + kSize ? best : n;
  };

  auto buf = save<mode::NONE>(x);
  auto const& y = *cista::deserialize<data::vector<block>>(buf);
  auto n_wrong = 0U;
  for (auto i = 0U; i != n; ++i) {
    for (auto k = 0U; k != targets[i].size(); ++k) {
      auto const target = targets[i][k];
      auto owner = find(i + 1U, target);
      if (owner == n) {  // not saved yet: found at the end
        owner = find(n, target);
      }
      auto const* const expected =
          owner == n ? nullptr : &y[owner].items_[target - starts[owner]];
      n_wrong += y[i].pointers_[k].get() == expected ? 0U : 1U;
    }
  }
  CHECK(n_wrong == 0U);
}

}  // namespace indexed_pointer_test

using namespace indexed_pointer_test;

TEST_CASE("indexed vectors: pointers between many vectors") {
  check_blocks<mode::NONE>();
  check_blocks<mode::SERIALIZE_BIG_ENDIAN>();
  check_blocks<mode::DEEP_CHECK>();
}

// later_ does not own the element, but it is saved as an object of its own. The
// pointer was saved before, so it refers to the vector.
TEST_CASE("indexed vectors: an element that is saved again later") {
  auto x = saved_again{};
  for (auto i = 0U; i != 5U; ++i) {
    x.items_.push_back(item{i, 0U, 0U});
  }
  x.pointer_ = &x.items_[3U];
  x.later_ = data::unique_ptr<item>{&x.items_[3U], false};

  auto buf = save<mode::NONE>(x);
  auto const& y = *cista::deserialize<saved_again>(buf);
  CHECK(y.later_->id_ == 3U);
  CHECK(y.later_.get() != &y.items_[3U]);
  CHECK(y.pointer_ == &y.items_[3U]);
}

// The end of a vector is not an element, even if another one starts there.
TEST_CASE("indexed vectors: a pointer to the end") {
  auto x = data::vector<block>{};
  x.resize(1U);
  x[0U].items_.resize(4U);
  x[0U].pointers_.emplace_back(x[0U].items_.data() + 4U);
  x[0U].pointers_.emplace_back(x[0U].items_.data() + 3U);
  auto buf = save<mode::NONE>(x);
  auto const& y = *cista::deserialize<data::vector<block>>(buf);
  CHECK(y[0U].pointers_[0U] == nullptr);
  CHECK(y[0U].pointers_[1U] == &y[0U].items_[3U]);
}

TEST_CASE("indexed vectors: any order of their memory") {
  constexpr auto const n = 400U;
  auto starts = std::vector<unsigned>(n);
  auto const check = [&]() {
    for (auto const step : {1U, 7U, 90U, n}) {
      CAPTURE(step);
      check_order(starts, step);
    }
  };
  for (auto i = 0U; i != n; ++i) {
    starts[i] = i * 5U;
  }
  check();  // ascending
  std::reverse(begin(starts), end(starts));
  check();  // descending
  auto gen = std::mt19937{1U};
  std::shuffle(begin(starts), end(starts), gen);
  check();

  // Mostly ascending, like the memory of many small allocations.
  std::sort(begin(starts), end(starts));
  for (auto i = 0U; i != n / 10U; ++i) {
    std::swap(starts[gen() % n], starts[gen() % n]);
  }
  check();

  // The same elements several times, then vectors that overlap.
  for (auto& s : starts) {
    s = gen() % (n / 4U) * 5U;
  }
  check();
  for (auto& s : starts) {
    s = gen() % n;
  }
  check();
}
