#pragma once

// Saving to memory without a call of the buffer for every write.
//
// serialize() makes many small writes. A cista::buf checks its size for each of
// them and sets the new bytes to 0 before it copies to them. A memory_target
// writes behind the end of the buffer, as far as its capacity goes. The buffer
// gets its new size at the end.

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <algorithm>
#include <string_view>
#include <type_traits>

#include "cista/attributes.h"
#include "cista/buffer.h"
#include "cista/checksum.h"
#include "cista/engine/save_analysis.h"
#include "cista/force_inline.h"
#include "cista/huge_pages.h"
#include "cista/offset_t.h"
#include "cista/reflection/backend.h"
#include "cista/targets/buf.h"

#if CISTA_HAS_REFLECTION
#include "cista/reflection/type_model.h"
#endif

namespace cista::detail {

#if CISTA_HAS_REFLECTION

// The data member of t, or of one of its base classes, that has this name. If
// there is none: a null reflection.
consteval std::meta::info find_member(std::meta::info const t,
                                      std::string_view const name) {
  using namespace std::meta;
  for (auto const m : nonstatic_data_members_of(t, unchecked_access())) {
    if (has_identifier(m) && identifier_of(m) == name) {
      return m;
    }
  }
  for (auto const b : bases_of(t, unchecked_access())) {
    if (auto const m = find_member(type_of(b), name); m != info{}) {
      return m;
    }
  }
  return info{};
}

// std::vector has no function that adds elements without setting them, like
// std::string::resize_and_overwrite. So this changes the pointer to the end of
// the elements, which is a private member in libstdc++.
constexpr void set_size(byte_buf& v, std::size_t const size) {
  constexpr auto const impl = find_member(^^byte_buf, "_M_impl");
  constexpr auto const end = find_member(std::meta::type_of(impl), "_M_finish");
  v.[:impl:].[:end:] = v.data() + size;
}

// Within the capacity, a cista::buffer does the same.
inline void set_size(buffer& b, std::size_t const size) { b.resize(size); }

// Tries it with the standard library in use.
consteval bool can_set_size_of_vector() {
#if defined(_GLIBCXX_DEBUG) || defined(_GLIBCXX_SANITIZE_VECTOR)
  return false;  // The size is also known somewhere else.
#else
  constexpr auto const impl = find_member(^^byte_buf, "_M_impl");
  if constexpr (impl == std::meta::info{}) {
    return false;
  } else if constexpr (find_member(std::meta::type_of(impl), "_M_finish") ==
                       std::meta::info{}) {
    return false;
  } else {
    auto v = byte_buf{};
    v.reserve(2U);
    set_size(v, 1U);
    auto const is_set = v.size() == 1U && v.capacity() == 2U;
    set_size(v, 0U);
    return is_set;
  }
#endif
}

#endif

// Writes to the memory of a byte_buf or a cista::buffer. It knows only one kind
// of error: that there is no memory left.
template <typename Buf>
struct memory_target {
  explicit memory_target(Buf& b) : base_{b.data()}, size_{b.size()}, buf_{b} {
    set_capacity();
  }

  // Adds bytes that the caller has to set. Returns where they start.
  CISTA_FORCE_INLINE offset_t allocate(std::size_t const size,
                                       std::size_t const alignment) {
    // The same positions as in cista::buf.
    auto start = size_;
    if (alignment > 1U && start != 0U) {
      auto const unaligned = reinterpret_cast<std::uintptr_t>(base_ + start);
      start += (~unaligned + 1U) & (alignment - 1U);
    }
    if (start + size > capacity_) {
      grow(start + size);
    }
    if (start != size_) {
      // One store, not a call of memset(), if there is room for it: what is
      // behind the gap has not been written yet.
      if (alignment <= 8U && size_ + 8U <= capacity_) {
        std::memset(base_ + size_, 0, 8U);
      } else {
        std::memset(base_ + size_, 0, start - size_);
      }
    }
    size_ = start + size;
    return static_cast<offset_t>(start);
  }

  CISTA_FORCE_INLINE offset_t write(void const* ptr, std::size_t const size,
                                    std::size_t const alignment = 0U) {
    auto const start = allocate(size, alignment);
    if (size > kMaxCopySize) {
      copy(addr(start), ptr, size);
    } else {
      std::memcpy(addr(start), ptr, size);
    }
    return start;
  }

  template <typename T>
  CISTA_FORCE_INLINE void write(std::size_t const pos, T const& val) {
    std::memcpy(base_ + pos, &val, serialized_size<T>());
  }

  std::uint64_t checksum(offset_t const start) const noexcept {
    return cista::checksum(
        std::string_view{reinterpret_cast<char const*>(base_ + start),
                         size_ - static_cast<std::size_t>(start)});
  }

  void reserve(std::size_t const capacity) {
    buf_.reserve(capacity);
    base_ = buf_.data();
    set_capacity();
    use_huge_pages(base_, capacity_);
  }

  // The new content belongs to the buffer from here on.
  void finish() { set_size(buf_, size_); }

  std::uint8_t* addr(offset_t const offset) noexcept { return base_ + offset; }

  std::uint8_t* base_;
  std::size_t size_;
  // Keeps the two sizes apart: if they are neighbors, GCC gets two pointers of
  // a std::vector with one load. If they have just been written, this load has
  // to wait much longer than two separate ones.
  Buf& buf_;
  std::size_t capacity_;

private:
  CISTA_COLD void grow(std::size_t const needed) {
    finish();
    reserve(std::max(needed, 2U * capacity_));
  }

  void set_capacity() {
    if constexpr (std::is_same_v<Buf, buffer>) {
      capacity_ = buf_.capacity_;
    } else {
      capacity_ = buf_.capacity();
    }
  }
};

// Counts the bytes that serialize() writes.
struct size_target {
  CISTA_FORCE_INLINE offset_t write(void const*, std::size_t const size,
                                    std::size_t const alignment = 0U) {
    if (alignment > 1U) {
      size_ = (size_ + alignment - 1U) & ~(alignment - 1U);
      if (alignment > alignof(std::max_align_t)) {
        max_shift_ = std::max(max_shift_, alignment);
      }
    }
    auto const start = size_;
    size_ += size;
    return static_cast<offset_t>(start);
  }

  template <typename T>
  CISTA_FORCE_INLINE void write(std::size_t, T const&) {}

  // The alignment is the one of the address. The memory can start anywhere
  // between two multiples of a large alignment, which shifts everything by less
  // than the alignment.
  std::size_t max_size() const { return size_ + max_shift_; }

  std::size_t size_{0U};
  std::size_t max_shift_{0U};
};

template <typename Target>
struct is_memory_target : std::false_type {};
template <typename Buf>
struct is_memory_target<memory_target<Buf>> : std::true_type {};

// True if the context saves to a memory_target.
template <typename Ctx>
inline constexpr bool saves_to_memory_v =
    is_memory_target<std::remove_reference_t<decltype(Ctx::t_)>>::value;

// True if the context only counts the bytes.
template <typename Ctx>
inline constexpr bool saves_nothing_v =
    std::is_same_v<std::remove_reference_t<decltype(Ctx::t_)>, size_target>;

// True if a memory_target can take the place of the target to save a T: the
// functions of Cista do not care, but the ones of a user could.
template <typename TrackingContext, typename Target, typename T>
constexpr bool can_save_to_memory() {
#if CISTA_HAS_REFLECTION && !defined(CISTA_NO_DIRECT_SAVE)
  if constexpr (std::is_same_v<Target, buf<buffer>> ||
                (std::is_same_v<Target, buf<byte_buf>> &&
                 can_set_size_of_vector())) {
    return saved_by_cista_v<TrackingContext, T>;
  }
#endif
  return false;
}

}  // namespace cista::detail
