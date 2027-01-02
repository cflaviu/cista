#pragma once

// What the run-time benchmarks (runtime.cc, containers.cc) have in common.

#include <cstddef>
#include <cstdio>
#include <string>

#if defined(__linux__)
#include <linux/perf_event.h>
#include <sys/ioctl.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

#if defined(__GLIBC__) || __has_include(<malloc.h>)
#include <malloc.h>
#endif

#if __has_include(<valgrind/callgrind.h>)
#include <valgrind/callgrind.h>
#define BENCH_HAS_CALLGRIND 1
#else
#define BENCH_HAS_CALLGRIND 0
#endif

namespace bench {

// Counts the instructions in user space: with perf_event_open (Linux), or with
// callgrind if the program runs under it.
struct instr_counter {
  instr_counter() {
#if defined(__linux__)
    perf_event_attr pe{};
    pe.type = PERF_TYPE_HARDWARE;
    pe.size = sizeof(pe);
    pe.config = PERF_COUNT_HW_INSTRUCTIONS;
    pe.disabled = 1;
    pe.exclude_kernel = 1;
    pe.exclude_hv = 1;
    fd_ = static_cast<int>(syscall(SYS_perf_event_open, &pe, 0, -1, -1, 0));
#endif
  }
  ~instr_counter() {
#if defined(__linux__)
    if (fd_ != -1) {
      close(fd_);
    }
#endif
  }
  instr_counter(instr_counter const&) = delete;
  instr_counter& operator=(instr_counter const&) = delete;

  bool ok() const { return fd_ != -1; }

  void start() {
#if BENCH_HAS_CALLGRIND
    CALLGRIND_TOGGLE_COLLECT;
#endif
#if defined(__linux__)
    if (fd_ != -1) {
      ioctl(fd_, PERF_EVENT_IOC_RESET, 0);
      ioctl(fd_, PERF_EVENT_IOC_ENABLE, 0);
    }
#endif
  }

  long long stop() {
#if BENCH_HAS_CALLGRIND
    CALLGRIND_TOGGLE_COLLECT;
#endif
#if defined(__linux__)
    if (fd_ != -1) {
      ioctl(fd_, PERF_EVENT_IOC_DISABLE, 0);
      long long count = 0;
      if (read(fd_, &count, sizeof(count)) == sizeof(count)) {
        return count;
      }
    }
#endif
    return -1;
  }

  // Under callgrind: writes what has been counted since the last call, for
  // count_instructions.py. Does nothing otherwise.
  static void dump(std::string const& workload, char const* operation,
                   std::size_t const n) {
#if BENCH_HAS_CALLGRIND
    auto const label = workload + ' ' + operation + ' ' + std::to_string(n);
    CALLGRIND_DUMP_STATS_AT(label.c_str());
#else
    (void)workload;
    (void)operation;
    (void)n;
#endif
  }

  int fd_{-1};
};

template <typename T>
inline void do_not_optimize(T const& v) {
#if defined(__GNUC__)
  asm volatile("" : : "r,m"(v) : "memory");
#else
  static volatile auto sink = &v;
  (void)sink;
#endif
}

}  // namespace bench
