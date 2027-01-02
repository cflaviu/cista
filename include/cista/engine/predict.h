#pragma once

// Loading data that are where serialize() puts them.
//
// serialize() writes the memory blocks one after the other, in the order in
// which deserialize() visits them. So the loader can predict where every block
// starts. If all pointers are as predicted, and the last block ends in the
// buffer, then every block is in the buffer and aligned, and no two of them
// overlap. To find this out takes less than the usual checks.
//
// If anything is not as predicted, deserialize() starts again with its usual
// checks. They decide if the data are valid, and report errors.

#include <cstddef>
#include <cstdint>
#include <type_traits>

#include "cista/containers/offset_ptr.h"
#include "cista/containers/string.h"
#include "cista/containers/unique_ptr.h"
#include "cista/containers/vector.h"
#include "cista/force_inline.h"
#include "cista/mode.h"
#include "cista/reflection/backend.h"

namespace cista::detail {

template <typename Ctx>
inline constexpr bool is_predicting_v = false;

#if CISTA_HAS_REFLECTION

// The byte of a bool: it can have any value in a crafted buffer.
CISTA_FORCE_INLINE std::uint8_t byte_of(bool const& b) {
  return *reinterpret_cast<std::uint8_t const*>(&b);
}

// Takes the place of the deserialization_context in check_state(). A check that
// fails throws no exception, but sets has_failed().
template <mode Mode>
struct predicting_context {
  static constexpr auto const MODE = Mode;

  // The blocks are behind the root object.
  template <typename T>
  predicting_context(std::uint8_t const* from, std::uint8_t const* to,
                     T const* root)
      : next_{address_of(root + 1)},
        from_{address_of(from)},
        to_{address_of(to)} {}

  static CISTA_FORCE_INLINE std::uintptr_t address_of(void const* p) {
    return reinterpret_cast<std::uintptr_t>(p);
  }

  // The address that el refers to. (Not el.get(), which looks for a null
  // pointer first: that is not a valid address, so it is not as predicted.)
  template <typename T>
  static CISTA_FORCE_INLINE std::uintptr_t target_of(offset_ptr<T> const& el) {
    return address_of(&el) + static_cast<std::uintptr_t>(el.offset_);
  }

  // True if el refers to the next block, and this has n * Size bytes.
  template <std::size_t Size, typename T, typename N>
  CISTA_FORCE_INLINE bool is_next_block(offset_ptr<T> const& el,
                                        N const n) const {
    constexpr auto const kAlignment = std::uintptr_t{std::alignment_of_v<T>};
    constexpr auto const kMaxSize = std::size_t{1U} << 30U;
    // The product and the sum have 64 bits (see can_predict_v): with an n of 32
    // bits, there can be no overflow.
    if constexpr (sizeof(N) > 4U || Size > kMaxSize) {
      if (n > (to_ - from_) / Size) [[unlikely]] {
        return false;
      }
    }
    auto const start = (next_ + kAlignment - 1U) & ~(kAlignment - 1U);
    if (target_of(el) != start) [[unlikely]] {
      return false;
    }
    next_ = start + static_cast<std::size_t>(n) * Size;
    // (Not `return next_ <= to_`: this makes the loop of GCC slower.)
    if (next_ > to_) [[unlikely]] {
      return false;
    }
    return true;
  }

  // --- The functions for check_state().

  template <typename T>
  CISTA_FORCE_INLINE void check_block(offset_ptr<T> const& el,
                                      std::size_t const size) const {
    require(is_next_block<1U>(el, size), "");
  }

  // The next block starts later than expected.
  void expect_gap(std::size_t const size) const { next_ += size; }

  // Not necessary: the blocks do not overlap.
  void claim(std::size_t) const {}

  template <typename T>
  CISTA_FORCE_INLINE void check_ptr(
      offset_ptr<T> const& el, std::size_t const size = size_of<T>()) const {
    if (el.offset_ != NULLPTR_OFFSET) {
      check_object<T>(target_of(el), size);
    }
  }

  template <typename T>
  CISTA_FORCE_INLINE void check_ptr(
      T const* el, std::size_t const size = size_of<T>()) const {
    check_object<T>(address_of(el), size);
  }

  template <typename T>
  static constexpr std::size_t size_of() {
    if constexpr (std::is_void_v<T>) {
      return 0U;
    } else {
      return sizeof(T);
    }
  }

  template <typename T>
  static constexpr std::size_t alignment_of() {
    if constexpr (std::is_void_v<T>) {
      return 1U;
    } else {
      return std::alignment_of_v<T>;
    }
  }

  template <typename T>
  CISTA_FORCE_INLINE void check_object(std::uintptr_t const pos,
                                       std::size_t const size) const {
    auto const buffer_size = to_ - from_;
    // One condition: with two of them, GCC keeps the result of the first one in
    // memory in some loops.
    require(size <= buffer_size && pos - from_ <= buffer_size - size &&
                pos % alignment_of<T>() == 0U,
            "");
  }

  CISTA_FORCE_INLINE void check_bool(bool const& b) const {
    require(byte_of(b) <= 1U, "");
  }

  CISTA_FORCE_INLINE void check_false(bool const& b, char const*) const {
    require(byte_of(b) == 0U, "");
  }

  CISTA_FORCE_INLINE void require(bool const condition, char const*) const {
    if (!condition) [[unlikely]] {
      has_failed_ = true;
    }
  }

  bool has_failed() const { return has_failed_; }

  std::uintptr_t mutable next_;  // the end of the last block
  std::uintptr_t from_, to_;
  std::uint32_t mutable depth_{0U};
  bool mutable has_failed_{false};
};

template <mode Mode>
inline constexpr bool is_predicting_v<predicting_context<Mode>> = true;
template <mode Mode>
inline constexpr bool is_predicting_v<predicting_context<Mode> const> = true;

template <typename T>
inline constexpr bool is_vector_v = false;
template <typename T, template <typename> typename Ptr, bool Indexed,
          typename SizeType>
inline constexpr bool is_vector_v<basic_vector<T, Ptr, Indexed, SizeType>> =
    true;

// The checks of check_state() as one condition, for the containers that data
// have most of.
template <mode Mode, typename T, template <typename> typename Ptr, bool Indexed,
          typename SizeType>
CISTA_FORCE_INLINE bool has_predicted_state(
    predicting_context<Mode> const& c,
    basic_vector<T, Ptr, Indexed, SizeType> const* el) {
  if (el->allocated_size_ != el->used_size_ ||
      byte_of(el->self_allocated_) != 0U) [[unlikely]] {
    return false;
  }
  if (el->used_size_ == 0U) {
    return el->el_.offset_ == NULLPTR_OFFSET;
  }
  return c.template is_next_block<sizeof(T)>(el->el_, el->used_size_);
}

template <mode Mode, typename T, typename Ptr>
CISTA_FORCE_INLINE bool has_predicted_state(
    predicting_context<Mode> const& c, basic_unique_ptr<T, Ptr> const* el) {
  return byte_of(el->self_allocated_) == 0U &&
         (el->el_.offset_ == NULLPTR_OFFSET ||
          c.template is_next_block<sizeof(T)>(el->el_, std::uint32_t{1U}));
}

template <mode Mode, typename Ptr>
CISTA_FORCE_INLINE bool has_predicted_state(predicting_context<Mode> const& c,
                                            generic_string<Ptr> const* el) {
  using CharT = typename generic_string<Ptr>::CharT;
  auto const is_short = byte_of(el->s_.is_short_);
  if (is_short == 1U) {
    return true;
  }
  if ((is_short | byte_of(el->h_.self_allocated_)) != 0U) [[unlikely]] {
    return false;
  }
  if (el->h_.size_ == 0U) {
    return el->h_.ptr_.offset_ == NULLPTR_OFFSET;
  }
  return c.template is_next_block<sizeof(CharT)>(el->h_.ptr_, el->h_.size_);
}

#endif

}  // namespace cista::detail
