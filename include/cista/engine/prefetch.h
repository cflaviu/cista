#pragma once

// Loading memory blocks into the cache before they are saved.
//
// Every element of a vector of strings can own a block on the heap. If these
// blocks are not one after the other, for example because the vector has been
// sorted, the processor cannot know where the next one is. It waits for the
// memory most of the time. The functions below tell it early enough, so that it
// loads many blocks at the same time.

#include <cstddef>
#include <cstdint>
#include <algorithm>
#include <type_traits>

#include "cista/containers/string.h"
#include "cista/containers/unique_ptr.h"
#include "cista/containers/vector.h"
#include "cista/engine/container_model.h"
#include "cista/engine/save_analysis.h"
#include "cista/force_inline.h"
#include "cista/reflection/backend.h"

namespace cista::detail {

#if CISTA_HAS_REFLECTION && !defined(CISTA_NO_PREFETCH)

// The block that an object owns itself, not through one of its members.
template <typename T, template <typename> typename Ptr, bool Indexed,
          typename Size, typename Allocator>
CISTA_FORCE_INLINE void const* owned_block(
    basic_vector<T, Ptr, Indexed, Size, Allocator> const& x) {
  return static_cast<T const*>(x.el_);
}

template <typename Ptr>
CISTA_FORCE_INLINE void const* owned_block(generic_string<Ptr> const& x) {
  return x.is_short() ? nullptr : x.data();
}

template <typename T, typename Ptr>
CISTA_FORCE_INLINE void const* owned_block(basic_unique_ptr<T, Ptr> const& x) {
  return static_cast<T const*>(x.el_);
}

template <typename T>
concept owns_block = requires(T const& x) { owned_block(x); };

// True if the generic function saves the members of a T one by one. A type with
// a function of its own may have members that cannot be read here.
template <typename Ctx, typename T>
inline constexpr bool saves_members_v =
    is_generic_serialize_v<Ctx, T> && is_reflected_aggregate_v<T>;

// True if a T or one of its members can own a block.
template <typename Ctx, typename T>
consteval bool may_own_blocks() {
  if constexpr (owns_block<T>) {
    return true;
  } else if constexpr (saves_members_v<Ctx, T>) {
    template for (constexpr auto m : fields_v<T>) {
      if (may_own_blocks<Ctx, std::remove_cv_t<field_type_t<m>>>()) {
        return true;
      }
    }
  }
  return false;
}

// Calls fn with every block that x or one of its members owns.
template <typename Ctx, typename T, typename Fn>
CISTA_FORCE_INLINE void for_each_block(T const& x, Fn&& fn) {
  if constexpr (owns_block<T>) {
    if (auto const* const block = owned_block(x); block != nullptr) {
      fn(block);
    }
  } else if constexpr (saves_members_v<Ctx, T>) {
    template for (constexpr auto m : fields_v<T>) {
      if constexpr (may_own_blocks<Ctx, std::remove_cv_t<field_type_t<m>>>()) {
        for_each_block<Ctx>(x.[:m:], fn);
      }
    }
  }
}

// The address of the first block of x, or 0.
template <typename Ctx, typename T>
CISTA_FORCE_INLINE std::uintptr_t first_block(T const& x) {
  auto first = std::uintptr_t{0U};
  for_each_block<Ctx>(x, [&](void const* const block) {
    first = first == 0U ? reinterpret_cast<std::uintptr_t>(block) : first;
  });
  return first;
}

// True if two elements own blocks that are not close to each other.
template <typename Ctx, typename T>
CISTA_FORCE_INLINE bool are_scattered(T const& a, T const& b) {
  constexpr auto const close = std::uintptr_t{4096U};
  auto const x = first_block<Ctx>(a);
  auto const y = first_block<Ctx>(b);
  return x != 0U && y != 0U && y - x + close > 2U * close;
}

template <typename Ctx, typename T>
void prefetch_blocks(T const* el, std::size_t const n) {
  // Two samples. If their blocks are close to each other, the processor sees by
  // itself what comes next, and the instructions below only cost time.
  if (n >= 2U && (are_scattered<Ctx>(el[0U], el[1U]) ||
                  are_scattered<Ctx>(el[n / 2U - 1U], el[n / 2U]))) {
    for (auto i = std::size_t{0U}; i != n; ++i) {
      for_each_block<Ctx>(
          el[i], [](void const* const block) { __builtin_prefetch(block); });
    }
  }
}

// Called before element i of an array is saved. Loads the blocks of the
// elements that follow soon, 16 elements at a time.
template <typename Ctx, typename T>
CISTA_FORCE_INLINE void prefetch_after(Ctx const&, T const* el,
                                       std::size_t const i,
                                       std::size_t const size) {
  if constexpr (may_own_blocks<Ctx, T>()) {
    constexpr auto const block = std::size_t{16U};
    if (i % block == 0U && size - i > block) {
      prefetch_blocks<Ctx>(el + i + block, std::min(block, size - i - block));
    }
  }
}

#else

template <typename Ctx, typename T>
CISTA_FORCE_INLINE void prefetch_after(Ctx const&, T const*, std::size_t,
                                       std::size_t) {}

#endif

}  // namespace cista::detail
