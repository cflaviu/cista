#pragma once

#include <cinttypes>
#include <cstddef>

#if defined(__linux__) && !defined(CISTA_NO_HUGE_PAGES)
#include <sys/mman.h>
#include <unistd.h>
#endif

#include "cista/unused_param.h"

namespace cista {

constexpr auto const kHugePageSize = std::size_t{2U} << 20U;

// The first access to every page of new memory is a page fault. For pages of
// 4 kB, this takes longer than to write to them. So large blocks ask for pages
// of 2 MB: by default, most Linux distributions only use them on request. This
// is a hint, nothing depends on it. It is not worth a system call for small
// blocks. CISTA_NO_HUGE_PAGES turns it off.
inline void use_huge_pages(void* ptr, std::size_t const size) noexcept {
#if defined(__linux__) && !defined(CISTA_NO_HUGE_PAGES) && \
    defined(MADV_HUGEPAGE)
  auto const start = reinterpret_cast<std::uintptr_t>(ptr);
  // There has to be space for a complete page, wherever the block starts.
  if (size >= 2U * kHugePageSize ||
      (size >= kHugePageSize && start % kHugePageSize == 0U)) {
    auto const page_size = static_cast<std::uintptr_t>(::sysconf(_SC_PAGESIZE));
    auto const from = (start + page_size - 1U) & ~(page_size - 1U);
    auto const to = (start + size) & ~(page_size - 1U);
    ::madvise(reinterpret_cast<void*>(from), to - from, MADV_HUGEPAGE);
  }
#else
  CISTA_UNUSED_PARAM(ptr)
  CISTA_UNUSED_PARAM(size)
#endif
}

}  // namespace cista
