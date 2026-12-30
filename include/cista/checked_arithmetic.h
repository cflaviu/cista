#pragma once

#include <limits>
#include <stdexcept>

#include "cista/attributes.h"
#include "cista/decay.h"
#include "cista/exception.h"
#include "cista/force_inline.h"

namespace cista {

namespace detail {
[[noreturn]] CISTA_COLD inline void throw_overflow() {
  throw_exception(std::overflow_error("addition overflow"));
}
}  // namespace detail

template <typename Arg, typename... Args>
CISTA_FORCE_INLINE Arg checked_addition(Arg a1, Args... aN) {
  using Type = decay_t<Arg>;

  auto add_if_ok = [&](Arg const x) CISTA_LAMBDA_INLINE {
    if (x == 0) {
      return;
    }
    if (((x < 0) && (a1 < std::numeric_limits<Type>::min() - x)) ||
        ((x > 0) && (a1 > std::numeric_limits<Type>::max() - x))) {
      detail::throw_overflow();
    }
    a1 = a1 + x;
  };
  (add_if_ok(aN), ...);
  return a1;
}

template <typename Arg, typename... Args>
CISTA_FORCE_INLINE Arg checked_multiplication(Arg a1, Args... aN) {
  using Type = decay_t<Arg>;
  auto multiply_if_ok = [&](auto x) CISTA_LAMBDA_INLINE {
    if (a1 != 0 && ((std::numeric_limits<Type>::max() / a1) < x)) {
      detail::throw_overflow();
    }
    a1 = static_cast<Type>(a1 * x);
  };
  (multiply_if_ok(aN), ...);
  return a1;
}

}  // namespace cista
