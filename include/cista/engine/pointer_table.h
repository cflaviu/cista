#pragma once

// Finds the objects that non-owning pointers refer to, after everything else
// has been saved.
//
// Then the number of objects is known, so the table gets its final size at
// once. And the next pointers are known, so the processor can load their slots
// into the cache while a pointer is resolved.

#include <cstddef>
#include <cstdint>
#include <algorithm>
#include <memory>
#include <new>
#include <type_traits>

#include "cista/aligned_alloc.h"
#include "cista/attributes.h"
#include "cista/exception.h"
#include "cista/force_inline.h"
#include "cista/huge_pages.h"
#include "cista/next_power_of_2.h"
#include "cista/offset_t.h"
#include "cista/unused_param.h"

namespace cista {

// An object and where it is saved, or a pointer and where its offset goes.
struct pending_offset {
  void const* origin_ptr_;
  offset_t pos_;
};

namespace detail {

struct free_temporary_memory {
  void operator()(void* const ptr) const noexcept {
    CISTA_ALIGNED_FREE(alignment_, ptr);
  }
  std::size_t alignment_;
};

using temporary_memory = std::unique_ptr<void, free_temporary_memory>;

// Memory that is only needed while something is saved. If possible, large
// blocks consist of huge pages: page faults would take longer than all the work
// that is done with this memory.
inline temporary_memory get_temporary_memory(std::size_t const size) {
  if (size >= kHugePageSize / 2U) {
    auto const n = to_next_multiple(size, kHugePageSize);
    auto* const ptr = CISTA_ALIGNED_ALLOC(kHugePageSize, n);
    if (ptr != nullptr) {
      use_huge_pages(ptr, n);
      return {ptr, free_temporary_memory{kHugePageSize}};
    }
    // Not every allocator supports such an alignment.
  }
  constexpr auto const kAlignment = alignof(std::max_align_t);
  auto* const ptr = CISTA_ALIGNED_ALLOC(kAlignment, size);
  if (ptr == nullptr) {
    throw_exception(std::bad_alloc{});
  }
  return {ptr, free_temporary_memory{kAlignment}};
}

// A list that only gets longer. Its elements never move, so no more memory is
// touched than they need. (A std::vector copies them to a new place again and
// again.)
struct pending_list {
  pending_list() = default;
  ~pending_list() {
    if (second_ != nullptr) {
      free_blocks();
    }
  }
  pending_list(pending_list const&) = delete;
  pending_list& operator=(pending_list const&) = delete;

  CISTA_FORCE_INLINE void emplace_back(void const* const ptr,
                                       offset_t const pos) {
    if (next_ == end_) {
      add_block();
    }
    *next_ = {ptr, pos};
    ++next_;
  }

  bool empty() const noexcept { return next_ == &first_[0]; }

  std::size_t size() const noexcept {
    auto n = std::size_t{0U};
    for_each_block(
        [&](pending_offset const*, std::size_t const size) { n += size; });
    return n;
  }

  // Calls fn with every element. Calls ahead with every element that fn gets 16
  // steps later: time enough to load something into the cache.
  template <typename Fn, typename Ahead>
  void for_each(Fn&& fn, Ahead&& ahead) const {
    constexpr auto const kAhead = std::size_t{16U};
    for_each_block([&](pending_offset const* const x, std::size_t const n) {
      for (auto i = std::size_t{0U}; i != n; ++i) {
        if (n - i > kAhead) {
          ahead(x[i + kAhead]);
        }
        fn(x[i]);
      }
    });
  }

  template <typename Fn>
  void for_each(Fn&& fn) const {
    for_each(fn, [](pending_offset const&) {});
  }

private:
  struct block {
    temporary_memory mem_;
    std::size_t size_;
    block* next_;
  };

  // Calls fn with the first element and the number of elements of each block.
  template <typename Fn>
  void for_each_block(Fn&& fn) const {
    auto const* begin = &first_[0];
    auto const* end = begin + kFirstSize;
    for (auto const* b = second_; b != nullptr; b = b->next_) {
      fn(begin, static_cast<std::size_t>(end - begin));
      begin = static_cast<pending_offset const*>(b->mem_.get());
      end = begin + b->size_;
    }
    fn(begin, static_cast<std::size_t>(next_ - begin));
  }

  // Not a chain of std::unique_ptr: its destructor would be too long to be
  // inlined, but most lists have only the first block.
  CISTA_COLD void free_blocks() noexcept {
    for (auto* b = second_; b != nullptr;) {
      auto* const next = b->next_;
      delete b;
      b = next;
    }
  }

  CISTA_COLD void add_block() {
    constexpr auto const kMaxSize = kHugePageSize / sizeof(pending_offset);
    auto size = kFirstSize;
    auto* b = &second_;
    while (*b != nullptr) {
      size = (*b)->size_;
      b = &(*b)->next_;
    }
    size = std::min(size * 8U, kMaxSize);
    *b = new block{get_temporary_memory(size * sizeof(pending_offset)), size,
                   nullptr};
    next_ = static_cast<pending_offset*>((*b)->mem_.get());
    end_ = next_ + size;
  }

  // Short lists need no memory from the heap. The following blocks have 4 kB,
  // 32 kB, 256 kB and then always 2 MB.
  static constexpr auto const kFirstSize = std::size_t{32U};
  pending_offset first_[kFirstSize];

  block* second_{nullptr};
  pending_offset* next_{&first_[0]};
  pending_offset* end_{&first_[0] + kFirstSize};
};

struct pointer_table {
  // If an object has been saved more than once: finds the first one.
  explicit pointer_table(pending_list const& objects) {
    auto const size = objects.size();
    if (size > kFewSlots / 2U) {
      auto const n = next_power_of_two(static_cast<std::uint64_t>(size) * 2U);
      n_slots_ = static_cast<std::size_t>(n);
      mem_ = get_temporary_memory(n_slots_ * sizeof(pending_offset));
      slots_ = static_cast<pending_offset*>(mem_.get());
    }
    for (auto n = n_slots_; n != 1U; n /= 2U) {
      --shift_;
    }
    std::uninitialized_fill_n(slots_, n_slots_, pending_offset{nullptr, 0});

    objects.for_each(
        [&](pending_offset const& o) {
          auto& s = slots_[index_of(o.origin_ptr_)];
          if (s.origin_ptr_ == nullptr) {
            s = o;
          }
        },
        [&](pending_offset const& o) { prefetch(o.origin_ptr_); });
  }

  pointer_table(pointer_table const&) = delete;
  pointer_table& operator=(pointer_table const&) = delete;

  // nullptr if there is no such object.
  pending_offset const* find(void const* const ptr) const noexcept {
    auto const& s = slots_[index_of(ptr)];
    return s.origin_ptr_ == nullptr ? nullptr : &s;
  }

  void prefetch(void const* const ptr) const noexcept {
#if defined(__GNUC__) || defined(__clang__)
    __builtin_prefetch(&slots_[home_of(ptr)]);
#else
    CISTA_UNUSED_PARAM(ptr)
#endif
  }

private:
  // The slot where the search for ptr starts. Multiples of the golden ratio
  // spread objects with the same distance evenly, and the smaller the distance,
  // the better: so without the lowest bits, which are the same for all memory
  // blocks.
  std::size_t home_of(void const* const ptr) const noexcept {
    constexpr auto const kGoldenRatio = std::uint64_t{0x9E3779B97F4A7C15ULL};
    return static_cast<std::size_t>(
        ((static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(ptr)) >>
          4U) *
         kGoldenRatio) >>
        shift_);
  }

  // The slot with ptr, or the free one where it belongs. (There is one: at most
  // half of the slots are in use.)
  std::size_t index_of(void const* const ptr) const noexcept {
    auto i = home_of(ptr);
    while (slots_[i].origin_ptr_ != ptr && slots_[i].origin_ptr_ != nullptr) {
      i = (i + 1U) & (n_slots_ - 1U);
    }
    return i;
  }

  // Few objects need no memory from the heap.
  static constexpr auto const kFewSlots = std::size_t{32U};
  pending_offset few_[kFewSlots];

  temporary_memory mem_{nullptr, free_temporary_memory{}};
  pending_offset* slots_{&few_[0]};
  std::size_t n_slots_{kFewSlots};
  unsigned shift_{64U};
};

}  // namespace detail

}  // namespace cista
