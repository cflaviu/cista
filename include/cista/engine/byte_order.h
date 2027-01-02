#pragma once

// Saves and loads whole structs of numbers that are not copied as they are.
//
// If a struct only contains numbers, its big-endian form has the same bytes in
// another order. Reflection knows this order at compile time. So one
// instruction can convert 32 bytes, whatever members they belong to. The same
// instruction can set bytes to 0, for the padding with ZERO_PADDING. Loading
// uses the same order as saving: it is its own inverse.

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <algorithm>
#include <array>
#include <numeric>
#include <span>
#include <type_traits>
#include <utility>
#include <vector>

#include "cista/endian/conversion.h"
#include "cista/engine/container_model.h"
#include "cista/engine/load_analysis.h"
#include "cista/engine/save_analysis.h"
#include "cista/mode.h"
#include "cista/reflection/backend.h"
#include "cista/strong.h"

#if CISTA_HAS_REFLECTION

namespace cista::detail {

#if defined(__x86_64__) && !defined(CISTA_NO_BYTE_PERMUTATION)

// Reverses the bytes of every number in the T that starts at byte `at`:
// order[i] says which byte goes to the place of byte i. False if it depends on
// the value where the numbers are.
template <typename T>
consteval bool reverse_numbers(std::vector<std::size_t>& order,
                               std::size_t const at) {
  if constexpr (is_strong_v<T>) {
    return reverse_numbers<typename T::value_t>(order, at);
  } else if constexpr (std::is_scalar_v<T>) {
    if constexpr (has_byte_order_v<T>) {
      auto const first = order.begin() + static_cast<std::ptrdiff_t>(at);
      std::reverse(first, first + static_cast<std::ptrdiff_t>(sizeof(T)));
    }
    return true;
  } else if constexpr (std::is_union_v<T>) {
    return true;  // copied as it is
  } else if constexpr (std::is_array_v<T> || is_std_array<T>::value) {
    using Element = std::remove_cvref_t<decltype(std::declval<T&>()[0])>;
    auto r = true;
    for (auto i = std::size_t{0U}; i != sizeof(T) / sizeof(Element); ++i) {
      r = r && reverse_numbers<Element>(order, at + i * sizeof(Element));
    }
    return r;
  } else if constexpr (is_reflected_aggregate_v<T> &&
                       bit_fields_v<T>.size() == 0U) {
    auto r = true;
    template for (constexpr auto m : fields_v<T>) {
      r = r && reverse_numbers<std::remove_cv_t<field_type_t<m>>>(
                   order, at + static_cast<std::size_t>(
                                   std::meta::offset_of(m).bytes));
    }
    return r;
  } else {
    return false;
  }
}

// What has to be done with the bytes of a struct.
enum class byte_change : std::uint8_t {
  reverse_numbers = 1U,
  clear_padding = 2U,
  both = 3U
};

consteval bool includes(byte_change const a, byte_change const b) {
  return (std::to_underlying(a) & std::to_underlying(b)) != 0U;
}

// For the smallest number of blocks of 32 bytes that consist of complete T's:
// which byte of the same half of a block goes to every place, or kZeroByte.
// Empty if this is not possible for a T.
template <typename T, byte_change Change>
consteval std::span<std::uint8_t const> find_byte_order() {
  constexpr auto const kSize = std::lcm(sizeof(T), std::size_t{32U});
  constexpr auto const kHalf = std::size_t{16U};
  constexpr auto const kZeroByte = std::uint8_t{0x80U};
  if (kSize > 2048U) {
    return {};
  }
  auto const in_place = [] {
    auto r = std::vector<std::size_t>(kSize);
    std::ranges::iota(r, std::size_t{0U});
    return r;
  }();
  auto reversed = in_place;
  for (auto i = std::size_t{0U}; i != kSize; i += sizeof(T)) {
    // Also if nothing has to be reversed: for other types, the bytes of the
    // padding can depend on the value.
    if (!reverse_numbers<T>(reversed, i)) {
      return {};
    }
  }
  auto const& order =
      includes(Change, byte_change::reverse_numbers) ? reversed : in_place;
  auto r = std::vector<std::uint8_t>{};
  for (auto i = std::size_t{0U}; i != kSize; ++i) {
    if (order[i] / kHalf != i / kHalf) {
      return {};  // The instruction moves no byte to the other half.
    }
    r.push_back(static_cast<std::uint8_t>(order[i] % kHalf));
  }
  if constexpr (includes(Change, byte_change::clear_padding)) {
    for (auto const& padding : padding_v<T>) {
      for (auto i = padding.offset_; i < kSize; i += sizeof(T)) {
        std::ranges::fill_n(r.begin() + static_cast<std::ptrdiff_t>(i),
                            static_cast<std::ptrdiff_t>(padding.size_),
                            kZeroByte);
      }
    }
  }
  return std::define_static_array(r);
}

template <typename T, byte_change Change>
inline constexpr auto const byte_order_v = find_byte_order<T, Change>();

// Converts n times the blocks that byte_order_v<T, Change> is for.
template <typename T, byte_change Change>
[[gnu::target("avx2"), gnu::noinline]] void convert_blocks(
    std::uint8_t* to, std::uint8_t const* from, std::size_t n) {
  using block = char [[gnu::vector_size(32)]];
  constexpr auto const order = byte_order_v<T, Change>;
  for (; n != 0U; --n, from += order.size(), to += order.size()) {
#pragma GCC unroll 64
    for (auto i = std::size_t{0U}; i != order.size(); i += sizeof(block)) {
      block x, block_order;
      std::memcpy(&x, from + i, sizeof(x));
      std::memcpy(&block_order, order.data() + i, sizeof(block_order));
      x = __builtin_ia32_pshufb256(x, block_order);
      std::memcpy(to + i, &x, sizeof(x));
    }
  }
}

// Converts the first elements, as many as possible, and returns their number.
// They can stay where they are (to == from).
template <byte_change Change, typename T>
std::size_t convert_elements(void* const to, T const* const from,
                             std::size_t const n) {
  constexpr auto const n_elements = byte_order_v<T, Change>.size() / sizeof(T);
  if (n < n_elements || !__builtin_cpu_supports("avx2")) {
    return 0U;
  }
  convert_blocks<T, Change>(static_cast<std::uint8_t*>(to),
                            reinterpret_cast<std::uint8_t const*>(from),
                            n / n_elements);
  return n / n_elements * n_elements;
}

// What saving does with the bytes of a struct that it does not copy as it is.
template <typename Ctx>
inline constexpr auto const saved_byte_change_v =
    !zero_padding_v<Ctx>                        ? byte_change::reverse_numbers
    : !endian_conversion_necessary<Ctx::MODE>() ? byte_change::clear_padding
                                                : byte_change::both;

// True if saving a T only changes the order of its bytes, or sets the padding
// to 0.
template <typename Ctx, typename T>
consteval bool ser_only_converts() {
  if constexpr (!endian_conversion_necessary<Ctx::MODE>() &&
                !zero_padding_v<Ctx>) {
    return false;
  } else if constexpr (ser_verbatim_v<typename Ctx::copies_numbers, T> &&
                       saved_by_cista_v<Ctx, T>) {
    return !byte_order_v<T, saved_byte_change_v<Ctx>>.empty();
  } else {
    return false;
  }
}

// True if loading a T only changes the order of its bytes.
template <typename Ctx, typename T>
consteval bool des_only_reorders() {
  if constexpr (!endian_conversion_necessary<Ctx::MODE>() ||
                is_mode_enabled(Ctx::MODE, mode::_PHASE_II)) {
    return false;
  } else if constexpr (des_verbatim_v<typename Ctx::in_native_order, T> &&
                       loaded_by_cista_v<Ctx, T>) {
    return !byte_order_v<T, byte_change::reverse_numbers>.empty();
  } else {
    return false;
  }
}

#else

enum class byte_change : std::uint8_t { reverse_numbers };

template <typename Ctx>
inline constexpr auto const saved_byte_change_v = byte_change::reverse_numbers;

template <byte_change, typename T>
constexpr std::size_t convert_elements(void*, T const*, std::size_t) {
  return 0U;
}

template <typename Ctx, typename T>
consteval bool ser_only_converts() {
  return false;
}

template <typename Ctx, typename T>
consteval bool des_only_reorders() {
  return false;
}

#endif

// True for vectors whose elements only need another byte order.
template <typename Ctx, typename T>
inline constexpr bool reorders_elements_v = false;
template <typename Ctx, typename T, template <typename> typename Ptr,
          bool Indexed, typename Size, typename Allocator>
inline constexpr bool
    reorders_elements_v<Ctx, basic_vector<T, Ptr, Indexed, Size, Allocator>> =
        des_only_reorders<Ctx, T>();

}  // namespace cista::detail

#endif
