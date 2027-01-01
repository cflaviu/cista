#pragma once

// Finds the indexed vector that a pointer points into.
//
// A pointer needs its answer at once, also while vectors are still being added:
// if an element is saved a second time later, the first copy counts. So the
// vectors cannot simply be sorted at the end.
//
// Most of the time, the memory of the vectors is in ascending order already.
// Then there is one sorted array, which only gets longer. Everything else is
// collected in a small sorted array. If this is full, it is kept as it is, and
// merged with the one before as soon as that one is not much larger.

#include <cstddef>
#include <cstdint>
#include <algorithm>
#include <iterator>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "cista/force_inline.h"
#include "cista/offset_t.h"

namespace cista {

// Where a vector is saved, and its size in bytes.
struct vector_range {
  bool contains(void const* begin, void const* ptr) const noexcept {
    // If ptr is less than begin, the difference is larger than every size.
    return reinterpret_cast<std::uintptr_t>(ptr) -
               reinterpret_cast<std::uintptr_t>(begin) <
           size_;
  }

  offset_t offset_of(void const* begin, void const* ptr) const noexcept {
    return start_ +
           static_cast<offset_t>(reinterpret_cast<std::uintptr_t>(ptr) -
                                 reinterpret_cast<std::uintptr_t>(begin));
  }

  offset_t start_;
  std::size_t size_;
};

namespace detail {

struct sorted_ranges {
  struct entry {
    std::uintptr_t from_;
    vector_range range_;
  };

  void add(void const* const ptr, vector_range const& range) {
    auto const r = entry{reinterpret_cast<std::uintptr_t>(ptr), range};
    if (runs_.empty()) {
      runs_.emplace_back();
    } else if (r.from_ <= last_) {
      add_to_tail(r);
      return;
    }
    runs_.front().push_back(r);
    last_ = r.from_;
    ++size_;
  }

  // The last range that does not start behind ptr, or nullptr.
  entry const* find(void const* const ptr) {
    // Searching one array is faster. Merging all of them takes as long as some
    // searches, so it has to wait for a number of them.
    if ((runs_.size() > 1U || tail_.size() > kTail / 4U) &&
        ++searches_ > size_ / 8U) {
      merge_all();
    }
    auto const x = reinterpret_cast<std::uintptr_t>(ptr);
    entry const* r = nullptr;
    for (auto const& run : runs_) {
      r = last_of(r, find_in(run, x));
    }
    return last_of(r, find_in(tail_, x));
  }

private:
  using run = std::vector<entry>;  // sorted by address

  static constexpr auto const kTail = std::size_t{32U};

  // Of two ranges with the same address, the one that has been added first: a.
  static CISTA_FORCE_INLINE entry const* last_of(
      entry const* const a, entry const* const b) noexcept {
    return a == nullptr || (b != nullptr && b->from_ > a->from_) ? b : a;
  }

  // The last range that does not start behind x. No branch depends on the
  // addresses: nobody could predict it.
  static CISTA_FORCE_INLINE entry const* find_in(
      run const& v, std::uintptr_t const x) noexcept {
    auto const* first = v.data();
    auto n = v.size();
    if (n == 0U || first->from_ > x) {
      return nullptr;
    }
    while (n > 1U) {
      auto const half = n / 2U;
      first += first[half].from_ <= x ? half : 0U;
      n -= half;
    }
    return first;
  }

  void add_to_tail(entry const& r) {
    auto const it = std::lower_bound(
        begin(tail_), end(tail_), r.from_,
        [](entry const& a, std::uintptr_t const b) { return a.from_ < b; });
    if (it != end(tail_) && it->from_ == r.from_) {
      return;
    }
    tail_.insert(it, r);
    ++size_;
    if (tail_.size() == kTail) {
      finish_tail();
      while (runs_.size() > 1U &&
             runs_[runs_.size() - 2U].size() / 8U < runs_.back().size()) {
        merge_last_two();
      }
    }
  }

  void finish_tail() {
    if (!tail_.empty()) {
      runs_.push_back(std::move(tail_));
      tail_ = run{};
    }
  }

  void merge_all() {
    finish_tail();
    while (runs_.size() > 1U) {
      merge_last_two();
    }
    size_ = runs_.front().size();
    searches_ = 0U;
  }

  // Merges the last run into the one before, from the end to the beginning. So
  // it needs no other memory.
  void merge_last_two() {
    auto const newer = std::move(runs_.back());
    runs_.pop_back();
    auto& older = runs_.back();
    auto i = older.size();
    auto j = newer.size();
    auto to = i + j;
    older.resize(to);
    while (j != 0U) {
      if (i != 0U && older[i - 1U].from_ >= newer[j - 1U].from_) {
        if (older[i - 1U].from_ == newer[j - 1U].from_) {
          --j;
          continue;
        }
        older[--to] = older[--i];
      } else {
        older[--to] = newer[--j];
      }
    }
    // What is left if there were ranges with the same address.
    older.erase(std::next(begin(older), static_cast<std::ptrdiff_t>(i)),
                std::next(begin(older), static_cast<std::ptrdiff_t>(to)));
  }

  std::vector<run> runs_;  // The first one has the last address of all.
  run tail_;
  std::uintptr_t last_{0U};
  std::size_t size_{0U};
  std::size_t searches_{0U};
};

// Memory ranges of indexed vectors. Nothing but a pointer until the first one
// is added: most objects have none.
struct range_table {
  bool empty() const noexcept { return ranges_ == nullptr; }

  // If there is a range with this address already, it stays.
  void emplace(void const* const ptr, vector_range const& range) {
    if (ranges_ == nullptr) {
      ranges_ = std::make_unique<sorted_ranges>();
    }
    ranges_->add(ptr, range);
  }

  // Where the object at ptr is saved. Of all ranges that do not start behind
  // ptr, only the last one counts.
  std::optional<offset_t> offset_of(void const* const ptr) {
    if (ranges_ == nullptr) {
      return std::nullopt;
    }
    auto const* const e = ranges_->find(ptr);
    if (e == nullptr) {
      return std::nullopt;
    }
    auto const* const from = reinterpret_cast<void const*>(e->from_);
    return e->range_.contains(from, ptr)
               ? std::make_optional(e->range_.offset_of(from, ptr))
               : std::nullopt;
  }

private:
  std::unique_ptr<sorted_ranges> ranges_;
};

}  // namespace detail

}  // namespace cista
