#pragma once

// Tests the rectangles of an rtree four at a time, with SSE. Only for two
// dimensions of float, where a rectangle has 16 bytes: two numbers for the
// minimum, then two for the maximum. All others are compared number by number.
//
// Every x86-64 CPU has SSE. 32-bit builds do not use it here: without SSE, they
// calculate areas with other rounding errors, and the trees would differ.
// CISTA_NO_SSE turns it off.

#if !defined(CISTA_NO_SSE) && !defined(__CUDACC__) && \
    ((defined(__x86_64__) && defined(__SSE2__)) ||    \
     (defined(_M_X64) && !defined(_M_ARM64EC)))
#define CISTA_HAS_SSE 1
#else
#define CISTA_HAS_SSE 0
#endif

#if CISTA_HAS_SSE

#include <xmmintrin.h>

#include <cstdint>

#include "cista/force_inline.h"

namespace cista::detail {

// The maximum is negated, so that one comparison covers both ends. A rectangle
// passes unless one of its numbers is greater than its limit. So a comparison
// with something that is not a number never rejects a rectangle.
struct rect_filter {
  // For rectangles that have at least a point in common with r.
  CISTA_FORCE_INLINE static rect_filter intersects(
      float const* const r) noexcept {
    auto const x = _mm_loadu_ps(r);
    return {negate_max(_mm_shuffle_ps(x, x, _MM_SHUFFLE(1, 0, 3, 2)))};
  }

  // For rectangles with r inside.
  CISTA_FORCE_INLINE static rect_filter contains(
      float const* const r) noexcept {
    return {negate_max(_mm_loadu_ps(r))};
  }

  CISTA_FORCE_INLINE bool passes(float const* const r) const noexcept {
    return _mm_movemask_ps(above_limit(r)) == 0;
  }

  // Bit i is set if rectangle i of the four passes.
  CISTA_FORCE_INLINE std::uint32_t pass_4(float const* const r) const noexcept {
    auto const ab = any_of_pair(above_limit(r), above_limit(r + 4));
    auto const cd = any_of_pair(above_limit(r + 8), above_limit(r + 12));
    return static_cast<std::uint32_t>(_mm_movemask_ps(any_of_pair(ab, cd))) ^
           0xFU;
  }

  // The same for n rectangles, at most 64.
  CISTA_FORCE_INLINE std::uint64_t pass_n(
      float const* r, std::uint32_t const n) const noexcept {
    auto bits = std::uint64_t{0U};
    auto i = std::uint32_t{0U};
    for (; n - i >= 4U; i += 4U, r += 16) {
      bits |= std::uint64_t{pass_4(r)} << i;
    }
    for (; i != n; ++i, r += 4) {
      bits |= std::uint64_t{passes(r)} << i;
    }
    return bits;
  }

  CISTA_FORCE_INLINE static __m128 negate_max(__m128 const x) noexcept {
    return _mm_xor_ps(x, _mm_set_ps(-0.0F, -0.0F, 0.0F, 0.0F));
  }

  CISTA_FORCE_INLINE __m128 above_limit(float const* const r) const noexcept {
    return _mm_cmpgt_ps(negate_max(_mm_loadu_ps(r)), limits_);
  }

  // For the results of two comparisons: a0 | a1, a2 | a3, b0 | b1, b2 | b3.
  CISTA_FORCE_INLINE static __m128 any_of_pair(__m128 const a,
                                               __m128 const b) noexcept {
    return _mm_or_ps(_mm_shuffle_ps(a, b, _MM_SHUFFLE(2, 0, 2, 0)),
                     _mm_shuffle_ps(a, b, _MM_SHUFFLE(3, 1, 3, 1)));
  }

  __m128 limits_;
};

// Like std::min() and std::max() for each number: if one of both is not a
// number, r stays as it is.
CISTA_FORCE_INLINE void expand_rect(float* const r,
                                    float const* const other) noexcept {
  auto const a = _mm_loadu_ps(r);
  auto const b = _mm_loadu_ps(other);
  _mm_storeu_ps(r, _mm_shuffle_ps(_mm_min_ps(b, a), _mm_max_ps(b, a),
                                  _MM_SHUFFLE(3, 2, 1, 0)));
}

}  // namespace cista::detail

#endif
