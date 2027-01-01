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
#include <utility>

#include "cista/attributes.h"
#include "cista/containers/string.h"
#include "cista/containers/unique_ptr.h"
#include "cista/containers/vector.h"
#include "cista/engine/container_model.h"
#include "cista/engine/memory_target.h"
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

CISTA_FORCE_INLINE bool is_far(std::uintptr_t const a, std::uintptr_t const b) {
  constexpr auto const close = std::uintptr_t{4096U};
  return b - a + close > 2U * close;
}

// True if two elements own blocks that are not close to each other.
template <typename Ctx, typename T>
CISTA_FORCE_INLINE bool are_scattered(T const& a, T const& b) {
  auto const x = first_block<Ctx>(a);
  auto const y = first_block<Ctx>(b);
  return x != 0U && y != 0U && is_far(x, y);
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

// The elements in the block that x owns.
template <typename T>
struct owned_range {
  T const* el_;
  std::size_t size_;
};

template <typename T, template <typename> typename Ptr, bool Indexed,
          typename Size, typename Allocator>
CISTA_FORCE_INLINE owned_range<T> owned_elements(
    basic_vector<T, Ptr, Indexed, Size, Allocator> const& x) {
  return {static_cast<T const*>(x.el_), static_cast<std::size_t>(x.used_size_)};
}

template <typename T, typename Ptr>
CISTA_FORCE_INLINE owned_range<T> owned_elements(
    basic_unique_ptr<T, Ptr> const& x) {
  auto const* const el = static_cast<T const*>(x.el_);
  return {el, el == nullptr ? std::size_t{0U} : std::size_t{1U}};
}

template <typename T>
concept owns_elements = requires(T const& x) { owned_elements(x); };

template <typename T>
inline constexpr bool owns_one_element_v = false;
template <typename T, typename Ptr>
inline constexpr bool owns_one_element_v<basic_unique_ptr<T, Ptr>> = true;

// True if a T or one of its members can own elements that own blocks, too. Not
// if a function of the user saves the container: it may know that the elements
// cannot be read.
template <typename Ctx, typename T>
consteval bool may_own_inner_blocks() {
  if constexpr (owns_elements<T>) {
    if constexpr (is_container_serialize_v<Ctx, T>) {
      using Element = decltype(*owned_elements(std::declval<T const&>()).el_);
      return may_own_blocks<Ctx, std::remove_cvref_t<Element>>();
    }
  } else if constexpr (saves_members_v<Ctx, T>) {
    template for (constexpr auto m : fields_v<T>) {
      if (may_own_inner_blocks<Ctx, std::remove_cv_t<field_type_t<m>>>()) {
        return true;
      }
    }
  }
  return false;
}

// Calls fn with x, if it is a container whose elements can own blocks, or with
// every member of x that is one.
template <typename Ctx, typename T, typename Fn>
CISTA_FORCE_INLINE void for_each_container(T const& x, Fn&& fn) {
  if constexpr (owns_elements<T>) {
    fn(x);
  } else {
    template for (constexpr auto m : fields_v<T>) {
      if constexpr (may_own_inner_blocks<Ctx,
                                         std::remove_cv_t<field_type_t<m>>>()) {
        for_each_container<Ctx>(x.[:m:], fn);
      }
    }
  }
}

// The address of the first block that an element in a container of x owns, or
// 0. Also 0 if it is close to its vector: then loading the block of the vector
// is enough, and another loop over a few elements takes longer than it saves.
template <typename Ctx, typename T>
CISTA_FORCE_INLINE std::uintptr_t first_inner_block(T const& x) {
  auto first = std::uintptr_t{0U};
  for_each_container<Ctx>(x, [&]<typename C>(C const& container) {
    auto const elements = owned_elements(container);
    if (first == 0U && elements.size_ != 0U) {
      auto const inner = first_block<Ctx>(*elements.el_);
      if (owns_one_element_v<C> ||
          is_far(reinterpret_cast<std::uintptr_t>(elements.el_), inner)) {
        first = inner;
      }
    }
  });
  return first;
}

// Loads the blocks that an array of T needs soon, while its elements are saved
// one after the other.
template <typename Ctx, typename T>
struct prefetcher {
  // Elements that are looked at together.
  static constexpr auto const kGroup = std::size_t{16U};

  // Nobody reads the inner blocks while only the size is counted.
  static constexpr auto const kTwoLevels =
      !saves_nothing_v<Ctx> && may_own_inner_blocks<Ctx, T>();

  // Called before element i is saved.
  CISTA_FORCE_INLINE void before(T const* el, std::size_t const i,
                                 std::size_t const size) {
    if constexpr (kTwoLevels) {
      if (i == state_.next_) {
        state_ = look_ahead(el, i, size, state_.scattered_);
      }
    } else if constexpr (may_own_blocks<Ctx, T>()) {
      if (i % kGroup == 0U && size - i > kGroup) {
        prefetch_next_group(el, i, size);
      }
    }
  }

private:
  // Passed by value, so that the loop can keep it in registers.
  struct state {
    std::size_t next_{0U};  // look_ahead() has to be called before this element
    bool scattered_{false};  // the inner blocks are not close to each other
  };

  static CISTA_FORCE_INLINE void prefetch_next_group(T const* el,
                                                     std::size_t const i,
                                                     std::size_t const size) {
    prefetch_blocks<Ctx>(el + i + kGroup, std::min(kGroup, size - i - kGroup));
  }

  // Loads the blocks of the next group. If they contain elements with blocks of
  // their own, loads these, too, but later: the elements have to be there
  // first.
  CISTA_NEVER_INLINE static state look_ahead(T const* el, std::size_t const i,
                                             std::size_t const size,
                                             bool scattered) {
    constexpr auto const ahead = std::size_t{6U};
    if (i % kGroup == 0U && size - i > kGroup) {
      prefetch_next_group(el, i, size);
      if (i % (4U * kGroup) == 0U) {
        scattered = has_scattered_inner_blocks(el + i);
      }
      if (!scattered) {
        return {i + kGroup, false};
      }
    }
    if (!scattered || size - i <= ahead) {
      return {size, false};
    }
    for_each_container<Ctx>(el[i + ahead], [](auto const& container) {
      auto const elements = owned_elements(container);
      auto const n = std::min(elements.size_, kGroup);
      for (auto j = std::size_t{0U}; j != n; ++j) {
        for_each_block<Ctx>(elements.el_[j], [](void const* const block) {
          __builtin_prefetch(block);
        });
      }
    });
    return {i + 1U, true};
  }

  // Compares two inner blocks of the next four elements.
  static CISTA_FORCE_INLINE bool has_scattered_inner_blocks(T const* el) {
    auto last = std::uintptr_t{0U};
    for (auto i = std::size_t{0U}; i != 4U; ++i) {
      auto const block = first_inner_block<Ctx>(el[i]);
      if (last != 0U && block != 0U) {
        return is_far(last, block);
      }
      last = block != 0U ? block : last;
    }
    return false;
  }

  state state_;
};

#else

template <typename Ctx, typename T>
struct prefetcher {
  CISTA_FORCE_INLINE void before(T const*, std::size_t, std::size_t) {}
};

#endif

}  // namespace cista::detail
