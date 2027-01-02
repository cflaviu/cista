#pragma once

// The control bytes of a hash table, eight at a time.
//
// A table has one byte per slot, which is 0 to 127 if the slot is in use. The
// other values are EMPTY (0x80) and DELETED (0xFE). END (0xFF) and copies of
// the first eight bytes follow behind the last slot.

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <type_traits>

#include "cista/bit_counting.h"
#include "cista/endian/conversion.h"
#include "cista/endian/detection.h"
#include "cista/force_inline.h"

namespace cista::detail {

// The highest bit of every byte.
inline constexpr auto const kCtrlBits = std::uint64_t{0x8080808080808080ULL};

// The byte of the first slot is in the lowest bits.
CISTA_FORCE_INLINE std::uint64_t load_ctrl_group(
    std::uint8_t const* const ptr) noexcept {
  auto group = std::uint64_t{};
  std::memcpy(&group, ptr, sizeof(group));
#if defined(CISTA_BIG_ENDIAN)
  group = endian_swap(group);
#endif
  return group;
}

struct ctrl_counts {
  bool valid_;
  std::size_t full_, empty_;
};

// Counts the slots in use and the empty ones. valid_ is false if there is
// anything wrong with the bytes, or if the number of slots is not one of 15,
// 23, 31 and so on: the slots and END have to be at least two complete groups.
inline ctrl_counts count_ctrl_bytes(void const* const ctrl,
                                    std::size_t const capacity) noexcept {
  constexpr auto const kLow = ~kCtrlBits;
  constexpr auto const kDeleted = std::uint64_t{0x7E7E7E7E7E7E7E7EULL};

  auto const* const bytes = static_cast<std::uint8_t const*>(ctrl);
  if (capacity < 15U || capacity % 8U != 7U || bytes[capacity] != 0xFFU ||
      std::memcmp(bytes + capacity + 1U, bytes, 8U) != 0) {
    return {false, 0U, 0U};
  }

  auto valid = kCtrlBits;
  auto full = std::uint64_t{0U};  // eight counters of 8 bits
  auto empty = std::uint64_t{0U};
  auto const count = [&](std::uint64_t const group) {
    auto const low = group & kLow;
    // The highest bit of low + 0x7F is 0 only if low is 0.
    auto const is_full = ~group & kCtrlBits;
    auto const is_empty = group & ~(low + kLow) & kCtrlBits;
    auto const is_deleted = group & ~((low ^ kDeleted) + kLow) & kCtrlBits;
    valid &= is_full | is_empty | is_deleted;
    full += is_full >> 7U;
    empty += is_empty >> 7U;
  };
  auto const sum = [](std::uint64_t const counters) {
    constexpr auto const kEven = std::uint64_t{0x00FF00FF00FF00FFULL};
    auto const pairs = (counters & kEven) + ((counters >> 8U) & kEven);
    return static_cast<std::size_t>((pairs * 0x0001000100010001ULL) >> 48U);
  };

  auto counts = ctrl_counts{false, 0U, 0U};
  auto const last = capacity - 7U;  // The last group has 7 slots and END.
  for (auto i = std::size_t{0U}; i != last;) {
    auto const end = last - i > 255U * 8U ? i + 255U * 8U : last;
    for (; i != end; i += 8U) {
      count(load_ctrl_group(bytes + i));
    }
    counts.full_ += sum(full);
    counts.empty_ += sum(empty);
    full = 0U;
    empty = 0U;
  }
  // Replace END by EMPTY, which is not a slot.
  count(load_ctrl_group(bytes + last) & ~(std::uint64_t{0x7FU} << 56U));
  counts.full_ += sum(full);
  counts.empty_ += sum(empty) - 1U;
  counts.valid_ = valid == kCtrlBits;
  return counts;
}

// Calls fn(i) for every slot i in use, in ascending order. Never leaves the
// slots, whatever the bytes are. If fn returns a bool, false ends the loop.
//
// Reload: reads the bytes again after every call. This is for loading, where
// converting an entry of a crafted buffer could change the bytes behind it.
template <bool Reload, typename Fn>
CISTA_FORCE_INLINE void for_each_full(void const* const ctrl,
                                      std::size_t const capacity, Fn&& fn) {
  auto const* const bytes = static_cast<std::uint8_t const*>(ctrl);
  for (auto i = std::size_t{0U}; i < capacity; i += 8U) {
    auto slots = kCtrlBits;  // the ones that have not been visited
    if (capacity - i < 8U) {
      slots &= (std::uint64_t{1U} << ((capacity - i) * 8U)) - 1U;
    }
    for (auto full = ~load_ctrl_group(bytes + i) & slots; full != 0U;) {
      auto const bit = trailing_zeros(full);
      if constexpr (std::is_same_v<decltype(fn(i)), bool>) {
        if (!fn(i + bit / 8U)) {
          return;
        }
      } else {
        fn(i + bit / 8U);
      }
      if constexpr (Reload) {
        slots &= ~((std::uint64_t{2U} << bit) - 1U);
        full = ~load_ctrl_group(bytes + i) & slots;
      } else {
        full &= full - 1U;
      }
    }
  }
}

}  // namespace cista::detail
