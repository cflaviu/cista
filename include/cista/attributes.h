#pragma once

// Hints that keep the hot paths independent of the inlining heuristics of the
// compiler, which change with unrelated code in the same file.
//
//   CISTA_COLD     for functions that only throw: they stay out of line. A
//                  check then costs its caller a comparison and a call that is
//                  never reached, and small checking functions get inlined.
//   CISTA_NEVER_INLINE   for functions that are called, but not in every run of
//                  a hot loop: inlined, they would make the loop itself slower.
//
// And one that saves work:
//
//   CISTA_INDETERMINATE   for large local variables that are written before
//                  they are read. Without it, C++26 fills them with a fixed
//                  value first.
#if defined(__GNUC__) || defined(__clang__)
#define CISTA_COLD [[gnu::cold, gnu::noinline]]
#define CISTA_NEVER_INLINE [[gnu::noinline]]
#elif defined(_MSC_VER)
#define CISTA_COLD __declspec(noinline)
#define CISTA_NEVER_INLINE __declspec(noinline)
#else
#define CISTA_COLD
#define CISTA_NEVER_INLINE
#endif

#if defined(__has_cpp_attribute)
#if __has_cpp_attribute(indeterminate)
#define CISTA_INDETERMINATE [[indeterminate]]
#endif
#endif
#if !defined(CISTA_INDETERMINATE)
#define CISTA_INDETERMINATE
#endif
