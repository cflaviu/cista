#pragma once

#include <cstddef>
#include <cstdlib>
#include <memory>

#include "cista/next_power_of_2.h"

namespace cista {

template <typename T1, typename T2>
T1 to_next_multiple(T1 const n, T2 const multiple) noexcept {
  auto const r = n % multiple;
  return r == 0 ? n : n + multiple - r;
}

}  // namespace cista

#if CISTA_USE_MIMALLOC

#include "mimalloc.h"
#define CISTA_ALIGNED_ALLOC(alignment, size)                                  \
  (mi_malloc_aligned(                                                         \
      cista::to_next_multiple((size), cista::next_power_of_two((alignment))), \
      cista::next_power_of_two((alignment))))
#define CISTA_ALIGNED_FREE(alignment, ptr) \
  (mi_free_aligned((ptr), cista::next_power_of_two((alignment))))

#elif defined(_MSC_VER)

#define CISTA_ALIGNED_ALLOC(alignment, size) \
  (_aligned_malloc((size), cista::next_power_of_two((alignment))))
#define CISTA_ALIGNED_FREE(alignment, ptr) (_aligned_free((ptr)))

#elif defined(_LIBCPP_HAS_C11_FEATURES) || defined(_GLIBCXX_HAVE_ALIGNED_ALLOC)

#include <memory>
#define CISTA_ALIGNED_ALLOC(alignment, size) \
  (std::aligned_alloc(                       \
      cista::next_power_of_two((alignment)), \
      cista::to_next_multiple((size), cista::next_power_of_two((alignment)))))
#define CISTA_ALIGNED_FREE(alignment, ptr) std::free((ptr))

#elif defined(__unix__) || defined(__APPLE__)

// libc++ does not tell whether the system has std::aligned_alloc().
namespace cista::detail {

inline void* posix_aligned_alloc(std::size_t const alignment,
                                 std::size_t const size) noexcept {
  if (alignment <= alignof(std::max_align_t)) {
    return std::malloc(size);
  }
  void* ptr = nullptr;
  return ::posix_memalign(&ptr, alignment, size) == 0 ? ptr : nullptr;
}

}  // namespace cista::detail

#define CISTA_ALIGNED_ALLOC(alignment, size)                                 \
  (cista::detail::posix_aligned_alloc(cista::next_power_of_two((alignment)), \
                                      (size)))
#define CISTA_ALIGNED_FREE(alignment, ptr) (std::free((ptr)))

#else

#define CISTA_ALIGNED_ALLOC(alignment, size) (std::malloc((size)))
#define CISTA_ALIGNED_FREE(alignment, ptr) (std::free((ptr)))

#endif

namespace cista::detail {

// Memory for objects of type T, nullptr if there is none. malloc() aligns it
// for std::max_align_t, which is enough for most types.
template <typename T>
void* allocate_for(std::size_t const size) noexcept {
  if constexpr (alignof(T) > alignof(std::max_align_t)) {
    return CISTA_ALIGNED_ALLOC(alignof(T), size);
  } else {
    return std::malloc(size);  // NOLINT
  }
}

// Only for memory from allocate_for<T>(): with MSVC, std::free() cannot free
// aligned memory.
template <typename T>
void free_for(void* const ptr) noexcept {
  if constexpr (alignof(T) > alignof(std::max_align_t)) {
    CISTA_ALIGNED_FREE(alignof(T), ptr);
  } else {
    std::free(ptr);  // NOLINT
  }
}

}  // namespace cista::detail
