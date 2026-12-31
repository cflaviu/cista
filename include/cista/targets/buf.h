#pragma once

#include <cstdio>
#include <cstring>
#include <algorithm>
#include <memory>
#include <type_traits>
#include <utility>
#include <vector>

#include "cista/attributes.h"
#include "cista/checksum.h"
#include "cista/force_inline.h"
#include "cista/huge_pages.h"
#include "cista/offset_t.h"
#include "cista/serialized_size.h"
#include "cista/unused_param.h"
#include "cista/verify.h"

namespace cista {

using byte_buf = std::vector<std::uint8_t>;

namespace detail {

// Large blocks are copied in parts of this size. For more than some MB,
// memcpy() of glibc bypasses the caches. On some CPUs, this takes up to three
// times as long if the target is less than 700 bytes ahead of the source modulo
// 4096. That is normal here: both are from malloc(), and there is something in
// front of the data in the target. Much smaller parts have a similar problem:
// memcpy() copies them with "rep movsb".
inline constexpr auto const kMaxCopySize = std::size_t{1U} << 20U;

inline void copy(std::uint8_t* to, void const* from, std::size_t size) {
  auto const* bytes = static_cast<std::uint8_t const*>(from);
  while (size > kMaxCopySize) {
    std::memcpy(to, bytes, kMaxCopySize);
    to += kMaxCopySize;
    bytes += kMaxCopySize;
    size -= kMaxCopySize;
  }
  std::memcpy(to, bytes, size);
}

}  // namespace detail

template <typename Buf = byte_buf>
struct buf {
  buf() = default;
  explicit buf(Buf&& buf) : buf_{std::forward<Buf>(buf)} {}

  std::uint8_t* addr(offset_t const offset) noexcept {
    return (&buf_[0U]) + offset;
  }
  std::uint8_t* base() noexcept { return &buf_[0U]; }

  std::uint64_t checksum(offset_t const start = 0U) const noexcept {
    return cista::checksum(std::string_view{
        reinterpret_cast<char const*>(&buf_[static_cast<std::size_t>(start)]),
        buf_.size() - static_cast<std::size_t>(start)});
  }

  template <typename T>
  CISTA_FORCE_INLINE void write(std::size_t const pos, T const& val) {
    verify(buf_.size() >= pos + serialized_size<T>(), "out of bounds write");
    std::memcpy(&buf_[pos], &val, serialized_size<T>());
  }

  CISTA_FORCE_INLINE offset_t write(void const* ptr,
                                    std::size_t const num_bytes,
                                    std::size_t alignment = 0U) {
    auto start = static_cast<offset_t>(size());
    if (alignment > 1U && start != 0) {
      auto const unaligned = reinterpret_cast<std::uintptr_t>(addr(start));
      start += static_cast<offset_t>((~unaligned + 1U) & (alignment - 1U));
    }

    if constexpr (has_append_v) {
      // Append without zero-filling the new bytes first: only the alignment gap
      // is zero-filled, the data is copied once. Not worth a call of insert()
      // for a few bytes.
      if (num_bytes >= kMinAppendSize &&
          static_cast<std::size_t>(start) >= buf_.size()) {
        auto const* const bytes = static_cast<std::uint8_t const*>(ptr);
        if (num_bytes > detail::kMaxCopySize) {
          append_large_block(static_cast<std::size_t>(start), bytes, num_bytes);
        } else {
          buf_.resize(static_cast<std::size_t>(start));
          buf_.insert(buf_.end(), bytes, bytes + num_bytes);
        }
        return start;
      }
    }

    buf_.resize(static_cast<std::size_t>(start) + num_bytes);
    if constexpr (has_append_v) {
      std::memcpy(addr(start), ptr, num_bytes);
    } else {
      detail::copy(addr(start), ptr, num_bytes);
    }

    return start;
  }

  // Makes room for num_bytes more. The capacity grows geometrically.
  void make_room(std::size_t const num_bytes) {
    if constexpr (has_capacity_v) {
      if (num_bytes > buf_.capacity() - buf_.size()) {
        buf_.reserve(std::max<std::size_t>(buf_.size() + num_bytes,
                                           2U * buf_.capacity()));
        use_huge_pages(buf_.data(), buf_.capacity());
      }
    } else {
      CISTA_UNUSED_PARAM(num_bytes)
    }
  }

  CISTA_COLD void append_large_block(std::size_t const start,
                                     std::uint8_t const* bytes,
                                     std::size_t size) {
    make_room(start - buf_.size() + size);
    buf_.resize(start);
    while (size != 0U) {
      auto const n = std::min(size, detail::kMaxCopySize);
      buf_.insert(buf_.end(), bytes, bytes + n);
      bytes += n;
      size -= n;
    }
  }

  template <typename B, typename = void>
  struct has_append : std::false_type {};

  template <typename B>
  struct has_append<
      B, std::void_t<decltype(std::declval<B&>().insert(
             std::declval<B&>().end(), std::declval<std::uint8_t const*>(),
             std::declval<std::uint8_t const*>()))>> : std::true_type {};

  template <typename B, typename = void>
  struct has_capacity : std::false_type {};

  template <typename B>
  struct has_capacity<B, std::void_t<decltype(std::declval<B&>().reserve(
                             std::declval<B&>().capacity()))>>
      : std::true_type {};

  static constexpr bool has_append_v = has_append<Buf>::value;
  static constexpr bool has_capacity_v = has_capacity<Buf>::value;
  static constexpr auto const kMinAppendSize = std::size_t{256U};

  std::uint8_t& operator[](std::size_t const i) noexcept { return buf_[i]; }
  std::uint8_t const& operator[](std::size_t const i) const noexcept {
    return buf_[i];
  }
  std::size_t size() const noexcept { return buf_.size(); }
  void reset() { buf_.resize(0U); }
  void reserve(std::size_t const num_bytes) { buf_.reserve(num_bytes); }

  Buf buf_;
};

template <typename Buf>
buf(Buf&&) -> buf<Buf>;

}  // namespace cista
