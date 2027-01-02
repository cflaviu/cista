# Performance: Cista++ master vs Wirebuf main

Run time, instruction counts and compile time of Cista++ and of Wirebuf, its fork with
C++26 reflection. Measured on 2027-01-02.

**"Wirebuf main" means the code of commit `4070bc2`.** It includes everything
that sections 10.4 and 10.5 of the [implementation document](cpp26-implementation.md)
describe.

**It is compared with** two versions of the `master` branch of
[Cista++](https://github.com/felixguendling/cista):

| | Original Cista++ master | Improved Cista++ master |
|---|---|---|
| What it is | the last version before this work | has adopted several optimizations of this work (PR #297) |
| Commit | [`4d944895df53532dda89415d2ffbf3880001dad9`](https://github.com/felixguendling/cista/commit/4d944895df53532dda89415d2ffbf3880001dad9) | [`b42da7b39f1a1afdaf2beb584691ec2d4a45b951`](https://github.com/felixguendling/cista/commit/b42da7b39f1a1afdaf2beb584691ec2d4a45b951) |
| Commit time | 2026-12-23 19:54:29 UTC | 2026-12-30 20:52:22 UTC |
| Used in | section 5 | all other sections |

**"Cista++ master" without an addition means the improved one.** So the gains in the other
sections are only what Wirebuf adds to a version that is already faster than the original
one. Section 5 shows the gains over the original Cista++ master.

**One set of measurements.** The speedups in the [README](../README.md) and in
[section 11 of the implementation document](cpp26-implementation.md#11-performance) are
from the same run as the ones below. Earlier versions of this report measured the older
commits `3a09dab` and `b8bcb1e`, with fewer workloads. Do not compare their numbers with
these. Section 7 compares this version with `b8bcb1e`, measured in the same run.

| Build | Source | Compiler flags |
|---|---|---|
| original Cista++ master C++17 | `master` of Cista++ (`4d94489`) | `-std=c++17` |
| Cista++ master C++17 | improved `master` of Cista++ (`b42da7b`) | `-std=c++17` |
| Wirebuf main C++17 | Wirebuf (`4070bc2`), with `b42da7b` merged | `-std=c++17` |
| Wirebuf main C++26 | the same | `-std=c++26 -freflection` |
| Wirebuf before | `b8bcb1e`, only in sections 6 to 8 | both |

The compiler is GCC 16, except where a build is marked "Clang". All builds use
their default hash function: FNV1A in the original Cista++ master, WYHASH in the others.

## 1. Summary

- **Over the original Cista++ master, at `-O2`:** saving is 7.2× and loading 20× as
  fast with reflection, and 4.1× and 12× in C++17. The improved Cista++ master
  reaches 2.1× and 7.8× (section 5). All other numbers in this summary compare with
  the improved Cista++ master.
- **C++26 with reflection:** at `-O2`, saving is 3.4× and loading 2.60× as fast as
  on Cista++ `master` (geometric means). Without the messages with a type hash it is
  2.67× and 2.04×.
- **C++17:** 1.95× and 1.57×. Without the messages with a type hash it is 1.52×
  and 1.16×.
- **These averages are about the same as for `b8bcb1e`,** the version that the report
  measured before. The optimizations since then are for cases that the averages do not
  contain (sections 2, 6 and 7), for example, in C++17:
  - loading a graph with `DEEP_CHECK` (13.4×), a vector of bools (48×)
  - saving pointers into indexed vectors (4.3×), saving to a mapped file (5.8×)
  - copying a hash map (60×), searching an `rtree` (3.2×), comparing short strings (6.7×)
- **Messages with `WITH_VERSION` are 15× to 33× as fast** in C++17, and 15× to 73× with
  reflection: the type hash is a constant and no longer computed for each message.
- **Where reflection helps most**, compared with Wirebuf in C++17: loading `forest` with
  `DEEP_CHECK` (6.0×), saving `recs` to a new buffer (4.5×), saving `nested-strings`
  (4.0×), loading `wide-strings` (3.4×), saving big-endian data (3.0×), and loading
  `forest` (2.8×) and `strings` (2.7×).
- **Saving many small objects to a file** (`recs-file`) takes 1.5 ms instead of 499 ms.
- **Some results are more than 5% slower than on Cista++ `master`,** all of them in C++17
  (without `rtree-file` and loads that take about 1 µs or less, see section 2):
  - Loading `recs` takes 7% longer at `-O2`, and loading `recs-raw` 5%, with fewer
    instructions. At `-O3` they are not slower.
  - Saving `bools` takes 0.12 instead of 0.10 ms at `-O2`. At `-O3` it is faster.
  - Loading `raw-pointers` takes 7% longer at `-O3`. At `-O2` it is faster.
- **The output did not change:** the improved Cista++ `master` and every build of Wirebuf
  write byte-identical buffers for all 33 workloads.
- **Compiling wide structs** is 2.7× as fast with reflection and 2.8× as fast in
  C++17 (`-O2`).
- **A file that uses type hashes** compiles 2.1× as fast in C++17 and 1.2× as
  fast with reflection.

Two costs remain. Including the header takes about twice as long in C++26 as in C++17. It
does on Cista++ `master`, too. And it takes longer than before: 0.80 instead of 0.73 s in
C++17, and 1.72 instead of 1.50 s with reflection (section 8).

Geometric mean of the speedup in wall time over the improved Cista++ `master` in C++17:

| Build | Save, `-O2` | Load, `-O2` | Save, `-O3` | Load, `-O3` |
|---|---:|---:|---:|---:|
| Cista++ master C++26 | 1.02× | 1.03× | 1.09× | 1.04× |
| Wirebuf main C++17 | 1.95× | 1.57× | 2.00× | 1.70× |
| Wirebuf main C++26, packs | 1.92× | 1.57× | 2.00× | 1.70× |
| Wirebuf main C++26, engine | 3.4× | 2.60× | 3.6× | 2.73× |
| Wirebuf main C++17, Clang | 1.88× | 1.78× | 1.88× | 1.78× |

The same without `msg-version` and `msg-version-integrity`:

| Build | Save, `-O2` | Load, `-O2` | Save, `-O3` | Load, `-O3` |
|---|---:|---:|---:|---:|
| Cista++ master C++26 | 0.99× | 1.01× | 1.05× | 1.00× |
| Wirebuf main C++17 | 1.52× | 1.16× | 1.58× | 1.27× |
| Wirebuf main C++26, packs | 1.50× | 1.16× | 1.58× | 1.27× |
| Wirebuf main C++26, engine | 2.67× | 2.04× | 2.78× | 2.16× |
| Wirebuf main C++17, Clang | 1.48× | 1.35× | 1.48× | 1.36× |

"Packs" is the C++26 build without `-freflection`. The Clang row compares with
Cista++ `master` C++17 compiled by Clang. The load columns leave out `pods` and
`indexed-pods`, which every build loads in constant time. The save columns leave
out `recs-file` and `rtree-file`, the workloads that save to a file.

**The averages contain the same 24 workloads as in earlier versions of this report.** The
nine newer ones were added for cases that no benchmark covered, and most of them were
slow. So they would make the averages look better: with them, saving is 2.00× and loading
1.79× as fast in C++17 at `-O2`. They have tables of their own.

## 2. Wall time at `-O2`

Time for one operation on the whole data set; "gain" is Cista++ `master` C++17 divided
by the build. Section 9 describes the workloads.

### Save

| Workload | Cista++ master C++17 | Wirebuf main C++17 | Wirebuf main C++26 | C++17 gain | C++26 gain |
|---|---:|---:|---:|---:|---:|
| pods | 15.1 ms | 4.49 ms | 4.50 ms | 3.4× | 3.4× |
| pods-big-endian | 23.6 ms | 13.0 ms | 4.45 ms | 1.82× | 5.3× |
| recs | 10.2 ms | 5.77 ms | 3.54 ms | 1.77× | 2.89× |
| recs-new-buffer | 29.4 ms | 29.4 ms | 6.51 ms | 1.00× | 4.5× |
| recs-file | 499 ms | 1.49 ms | 1.47 ms | 334× | 340× |
| recs-raw | 10.2 ms | 5.63 ms | 3.63 ms | 1.81× | 2.80× |
| forest | 3.99 ms | 3.41 ms | 1.52 ms | 1.17× | 2.63× |
| forest-deep-check | 4.06 ms | 3.49 ms | 1.51 ms | 1.16× | 2.69× |
| msg | 12 ns | 10 ns | 4 ns | 1.18× | 2.64× |
| msg-new-buffer | 32 ns | 29 ns | 16 ns | 1.09× | 2.00× |
| msg-version | 440 ns | 13 ns | 6 ns | 32.8× | 73.4× |
| msg-version-integrity | 424 ns | 25 ns | 16 ns | 17.2× | 26.7× |
| msg-static-version | 14 ns | 13 ns | 6 ns | 1.13× | 2.53× |
| strings | 1.50 ms | 1.14 ms | 0.88 ms | 1.31× | 1.70× |
| strings-shuffled | 5.15 ms | 5.08 ms | 2.83 ms | 1.01× | 1.82× |
| deep-nesting | 1.01 ms | 0.97 ms | 0.56 ms | 1.03× | 1.78× |
| raw-pointers | 4.93 ms | 2.13 ms | 1.49 ms | 2.31× | 3.3× |
| hash-map | 0.27 ms | 0.14 ms | 0.15 ms | 1.96× | 1.83× |
| hash-map-strings | 1.04 ms | 0.80 ms | 0.55 ms | 1.30× | 1.89× |
| indexed-pods | 4.46 ms | 1.34 ms | 0.94 ms | 3.3× | 4.8× |
| ints-big-endian | 6.43 ms | 2.93 ms | 0.97 ms | 2.20× | 6.7× |
| wide-strings | 0.89 ms | 0.86 ms | 0.63 ms | 1.03× | 1.42× |
| rtree | 3.37 ms | 1.85 ms | 1.76 ms | 1.82× | 1.91× |
| rtree-file | 0.44 ms | 0.43 ms | 0.42 ms | 1.01× | 1.05× |

### Load

| Workload | Cista++ master C++17 | Wirebuf main C++17 | Wirebuf main C++26 | C++17 gain | C++26 gain |
|---|---:|---:|---:|---:|---:|
| pods | 280 ns | 280 ns | 290 ns | 1.00× | 0.97× |
| pods-big-endian | 3.12 ms | 3.07 ms | 2.71 ms | 1.02× | 1.15× |
| recs | 0.93 ms | 1.00 ms | 0.80 ms | 0.93× | 1.16× |
| recs-raw | 2.13 ms | 2.24 ms | 1.08 ms | 0.95× | 1.98× |
| forest | 0.86 ms | 0.78 ms | 0.28 ms | 1.10× | 3.1× |
| forest-deep-check | 1.81 ms | 1.63 ms | 0.27 ms | 1.11× | 6.6× |
| msg | 22 ns | 21 ns | 20 ns | 1.04× | 1.09× |
| msg-version | 457 ns | 21 ns | 21 ns | 21.7× | 22.2× |
| msg-version-integrity | 466 ns | 32 ns | 31 ns | 14.8× | 15.1× |
| msg-static-version | 22 ns | 21 ns | 21 ns | 1.04× | 1.07× |
| strings | 0.50 ms | 0.46 ms | 0.17 ms | 1.09× | 2.98× |
| strings-shuffled | 0.94 ms | 0.97 ms | 0.67 ms | 0.97× | 1.41× |
| deep-nesting | 0.24 ms | 0.22 ms | 0.12 ms | 1.12× | 2.06× |
| raw-pointers | 0.71 ms | 0.60 ms | 0.33 ms | 1.17× | 2.12× |
| hash-map | 0.15 ms | 0.03 ms | 0.03 ms | 4.8× | 4.5× |
| hash-map-strings | 0.47 ms | 0.40 ms | 0.25 ms | 1.17× | 1.89× |
| indexed-pods | 130 ns | 130 ns | 130 ns | 1.00× | 1.00× |
| ints-big-endian | 1.37 ms | 1.37 ms | 0.57 ms | 1.00× | 2.43× |
| wide-strings | 0.23 ms | 0.21 ms | 0.06 ms | 1.10× | 3.7× |
| rtree | 0.14 ms | 0.13 ms | 0.13 ms | 1.08× | 1.02× |

- The `msg` rows measure one small message. Each load is timed on its own, so
  about 20 ns of the time is the clock, and the real gain is larger than shown.
- `pods` and `indexed-pods` load in constant time. Their load times are single
  events of 50 to 300 ns and vary by more than a factor of 2: only the
  instruction counts can be compared.
- Saving goes to a buffer that is used again, except in the workloads whose names end in
  `-new-buffer` and `-file`. The time does not include a copy of the output.
- `rtree` nodes are saved in blocks of 1 MiB, from copies in which deleted
  entries are cleared.
- Saving `rtree-file` with Cista++ `master` took 0.4 to 0.5 ms in 10 of 27 rounds, and
  2.4 ms or more in the others. With Wirebuf, the median is 0.5 ms.

### Newer workloads

They are not part of the averages in section 1.

| Operation | Cista++ master C++17 | Wirebuf main C++17 | Wirebuf main C++26 | C++17 gain | C++26 gain |
|---|---:|---:|---:|---:|---:|
| recs-mmap save | 10.5 ms | 1.81 ms | 1.49 ms | 5.8× | 7.1× |
| nested-strings save | 7.76 ms | 7.28 ms | 1.83 ms | 1.07× | 4.2× |
| nested-strings load | 0.66 ms | 0.62 ms | 0.37 ms | 1.06× | 1.79× |
| nested-strings-shuffled save | 9.63 ms | 9.28 ms | 4.02 ms | 1.04× | 2.40× |
| nested-strings-shuffled load | 0.64 ms | 0.60 ms | 0.37 ms | 1.06× | 1.72× |
| raw-pointers-deep-check save | 4.19 ms | 2.21 ms | 1.49 ms | 1.90× | 2.81× |
| raw-pointers-deep-check load | 44.0 ms | 3.28 ms | 3.07 ms | 13.4× | 14.3× |
| one-pointer-deep-check save | 5.91 ms | 1.71 ms | 1.72 ms | 3.5× | 3.4× |
| one-pointer-deep-check load | 761 ns | 741 ns | 932 ns | 1.03× | 0.82× |
| indexed-vectors save | 33.7 ms | 7.94 ms | 8.61 ms | 4.3× | 3.9× |
| indexed-vectors load | 0.34 ms | 0.34 ms | 0.16 ms | 0.99× | 2.09× |
| indexed-vectors-in-turns save | 14.7 ms | 6.65 ms | 5.68 ms | 2.21× | 2.58× |
| indexed-vectors-in-turns load | 0.44 ms | 0.43 ms | 0.24 ms | 1.02× | 1.85× |
| bools save | 0.10 ms | 0.12 ms | 0.07 ms | 0.89× | 1.47× |
| bools load | 2.51 ms | 0.05 ms | 0.05 ms | 47.7× | 48.2× |
| padded-zero-padding save | 7.32 ms | 3.14 ms | 1.24 ms | 2.33× | 5.9× |
| padded-zero-padding load | 130 ns | 90 ns | 120 ns | 1.44× | 1.08× |

- Most of the gain with `DEEP_CHECK` comes from how the loader remembers what it has checked:
  one bit for each place where an object can be, instead of an entry in a tree.
- `one-pointer-deep-check` and `padded-zero-padding` load in about 1 µs or less, whatever
  the size. These times vary by more than a factor of 2.
- Saving `bools` is one copy of 4 MB, and its time varies: 0.10 to 0.17 ms with Cista++
  `master`, 0.12 to 0.18 ms in C++17, and 0.07 to 0.09 ms with reflection.

### Big-endian numbers in detail

The compiler flags matter for big-endian numbers. A separate program saves a vector of
5,000,000 integers into a new buffer with reserved memory:

| Compiler flags | Build | Instructions per integer | Time | Gain |
|---|---|---:|---:|---:|
| `-O2` | Cista++ master C++17 | 14.4 | 4.16 ms |  |
|  | Wirebuf main C++17 | 8.9 | 2.40 ms | 1.73× |
|  | Wirebuf main C++26 | 0.8 | 0.87 ms | 4.8× |
| `-O2 -mssse3` | Cista++ master C++17 | 14.4 | 4.10 ms |  |
|  | Wirebuf main C++17 | 3.0 | 1.86 ms | 2.20× |
|  | Wirebuf main C++26 | 0.8 | 0.86 ms | 4.8× |
| `-O3 -march=native` | Cista++ master C++17 | 15.4 | 4.29 ms |  |
|  | Wirebuf main C++17 | 0.7 | 1.78 ms | 2.41× |
|  | Wirebuf main C++26 | 0.8 | 0.87 ms | 4.9× |

- Cista++ `master` writes each converted number on its own, and checks the bounds of the
  buffer every time. The flags do not help it.
- Wirebuf `main` in C++17 converts 64 numbers in a local array and writes them with one
  check. The loop over these 64 numbers has no other exit, so the compiler can convert
  several numbers at once if SSSE3 or newer is allowed.
- With reflection, one instruction converts 32 bytes, and the result goes directly to the
  buffer. The program checks at run time if the processor has AVX2, so this needs no
  flags. It works for structs of numbers, too: see `pods-big-endian`.

Best of 8 rounds of 20 saves each, in random order. The slowest round was at most
19% above the best. Section 10 has the program.

## 3. Instructions at `-O2`

Instructions executed in user space. They hardly vary between runs, so they
show small differences better than wall time does.

### Save

| Workload | Cista++ master C++17 | Wirebuf main C++17 | Wirebuf main C++26 | C++17 gain | C++26 gain |
|---|---:|---:|---:|---:|---:|
| pods | 5.7 M | 3.7 M | 3.7 M | 1.51× | 1.51× |
| pods-big-endian | 171.7 M | 171.7 M | 9.5 M | 1.00× | 18.1× |
| recs | 61.9 M | 57.5 M | 38.1 M | 1.08× | 1.62× |
| recs-new-buffer | 67.0 M | 61.2 M | 46.2 M | 1.09× | 1.45× |
| recs-file | 119.1 M | 6.9 M | 7.2 M | 17.3× | 16.6× |
| recs-raw | 58.8 M | 56.0 M | 37.4 M | 1.05× | 1.57× |
| forest | 71.7 M | 69.4 M | 26.7 M | 1.03× | 2.69× |
| forest-deep-check | 71.7 M | 69.4 M | 26.7 M | 1.03× | 2.69× |
| msg | 237 | 240 | 111 | 0.99× | 2.14× |
| msg-new-buffer | 691 | 694 | 312 | 1.00× | 2.21× |
| msg-version | 7,337 | 299 | 126 | 24.5× | 58.2× |
| msg-version-integrity | 7,593 | 552 | 325 | 13.8× | 23.4× |
| msg-static-version | 292 | 299 | 126 | 0.98× | 2.32× |
| strings | 22.2 M | 22.4 M | 18.4 M | 0.99× | 1.21× |
| strings-shuffled | 22.2 M | 22.4 M | 20.4 M | 0.99× | 1.09× |
| deep-nesting | 18.4 M | 17.0 M | 12.4 M | 1.08× | 1.48× |
| raw-pointers | 67.6 M | 46.5 M | 30.1 M | 1.45× | 2.25× |
| hash-map | 307,737 | 296,058 | 295,556 | 1.04× | 1.04× |
| hash-map-strings | 13.2 M | 12.9 M | 7.3 M | 1.03× | 1.82× |
| indexed-pods | 8.3 M | 7.9 M | 934,952 | 1.04× | 8.8× |
| ints-big-endian | 71.4 M | 44.6 M | 3.8 M | 1.60× | 19.0× |
| wide-strings | 11.9 M | 12.4 M | 8.6 M | 0.95× | 1.38× |
| rtree | 1.3 M | 2.2 M | 2.2 M | 0.59× | 0.59× |
| rtree-file | 6,731 | 219,032 | 218,982 | 0.03× | 0.03× |

### Load

| Workload | Cista++ master C++17 | Wirebuf main C++17 | Wirebuf main C++26 | C++17 gain | C++26 gain |
|---|---:|---:|---:|---:|---:|
| pods | 358 | 314 | 289 | 1.14× | 1.24× |
| pods-big-endian | 54.0 M | 54.0 M | 9.5 M | 1.00× | 5.7× |
| recs | 25.2 M | 24.5 M | 8.9 M | 1.03× | 2.85× |
| recs-raw | 52.1 M | 50.1 M | 24.8 M | 1.04× | 2.10× |
| forest | 20.5 M | 19.5 M | 7.5 M | 1.05× | 2.73× |
| forest-deep-check | 42.0 M | 40.0 M | 7.5 M | 1.05× | 5.6× |
| msg | 351 | 322 | 288 | 1.09× | 1.22× |
| msg-version | 7,404 | 313 | 290 | 23.7× | 25.5× |
| msg-version-integrity | 7,595 | 516 | 493 | 14.7× | 15.4× |
| msg-static-version | 361 | 313 | 290 | 1.15× | 1.24× |
| strings | 12.8 M | 12.4 M | 5.3 M | 1.03× | 2.42× |
| strings-shuffled | 12.8 M | 12.4 M | 5.3 M | 1.03× | 2.42× |
| deep-nesting | 7.1 M | 6.4 M | 3.3 M | 1.10× | 2.13× |
| raw-pointers | 19.0 M | 17.1 M | 10.7 M | 1.11× | 1.78× |
| hash-map | 3.8 M | 792,857 | 792,846 | 4.8× | 4.8× |
| hash-map-strings | 7.5 M | 7.8 M | 3.4 M | 0.95× | 2.18× |
| indexed-pods | 358 | 314 | 289 | 1.14× | 1.24× |
| ints-big-endian | 30.0 M | 30.0 M | 3.8 M | 1.00× | 8.0× |
| wide-strings | 5.9 M | 5.5 M | 1.9 M | 1.07× | 3.1× |
| rtree | 320,259 | 618,712 | 618,698 | 0.52× | 0.52× |

### Newer workloads

| Operation | Cista++ master C++17 | Wirebuf main C++17 | Wirebuf main C++26 | C++17 gain | C++26 gain |
|---|---:|---:|---:|---:|---:|
| recs-mmap save | 4.4 M | 3.6 M | 7.2 M | 1.22× | 0.61× |
| nested-strings save | 35.2 M | 35.8 M | 30.2 M | 0.98× | 1.16× |
| nested-strings load | 17.6 M | 17.0 M | 8.9 M | 1.04× | 1.97× |
| nested-strings-shuffled save | 35.2 M | 35.8 M | 30.8 M | 0.98× | 1.14× |
| nested-strings-shuffled load | 17.6 M | 17.0 M | 8.9 M | 1.04× | 1.97× |
| raw-pointers-deep-check save | 60.8 M | 46.5 M | 30.1 M | 1.31× | 2.02× |
| raw-pointers-deep-check load | 324.4 M | 85.4 M | 77.9 M | 3.8× | 4.2× |
| one-pointer-deep-check save | 2.3 M | 1.5 M | 1.5 M | 1.53× | 1.53× |
| one-pointer-deep-check load | 1,068 | 1,090 | 1,086 | 0.98× | 0.98× |
| indexed-vectors save | 89.3 M | 89.2 M | 89.5 M | 1.00× | 1.00× |
| indexed-vectors load | 9.2 M | 9.1 M | 5.1 M | 1.01× | 1.80× |
| indexed-vectors-in-turns save | 98.2 M | 112.2 M | 85.9 M | 0.88× | 1.14× |
| indexed-vectors-in-turns load | 11.7 M | 11.1 M | 7.0 M | 1.05× | 1.66× |
| bools save | 187,987 | 148,279 | 147,953 | 1.27× | 1.27× |
| bools load | 56.0 M | 1.1 M | 1.1 M | 49.8× | 49.8× |
| padded-zero-padding save | 50.7 M | 37.1 M | 3.3 M | 1.37× | 15.6× |
| padded-zero-padding load | 357 | 300 | 287 | 1.19× | 1.24× |

- Loading an `rtree` executes more instructions, because Wirebuf `main` also
  checks that the tree is consistent. The time is about the same.
- Saving an `rtree` does, too, because deleted entries are cleared. It takes less time.
- Loading `hash-map-strings` executes 5% more instructions without reflection, but
  takes less time.
- In `rtree-file`, Cista++ `master` writes all nodes with one call, so the program itself
  has next to nothing to do.

## 4. Wall time at `-O3`

### Save

| Workload | Cista++ master C++17 | Wirebuf main C++17 | Wirebuf main C++26 | C++17 gain | C++26 gain |
|---|---:|---:|---:|---:|---:|
| pods | 15.2 ms | 4.56 ms | 4.58 ms | 3.3× | 3.3× |
| pods-big-endian | 23.5 ms | 13.0 ms | 4.42 ms | 1.81× | 5.3× |
| recs | 10.3 ms | 5.63 ms | 3.62 ms | 1.82× | 2.84× |
| recs-new-buffer | 30.2 ms | 28.7 ms | 6.61 ms | 1.05× | 4.6× |
| recs-file | 501 ms | 1.51 ms | 1.47 ms | 333× | 341× |
| recs-raw | 10.3 ms | 5.63 ms | 3.60 ms | 1.82× | 2.85× |
| forest | 4.76 ms | 3.21 ms | 1.50 ms | 1.48× | 3.2× |
| forest-deep-check | 4.82 ms | 3.18 ms | 1.56 ms | 1.52× | 3.1× |
| msg | 13 ns | 10 ns | 4 ns | 1.24× | 3.3× |
| msg-new-buffer | 33 ns | 30 ns | 15 ns | 1.10× | 2.18× |
| msg-version | 418 ns | 15 ns | 6 ns | 27.5× | 72.1× |
| msg-version-integrity | 397 ns | 23 ns | 13 ns | 17.2× | 31.5× |
| msg-static-version | 16 ns | 13 ns | 6 ns | 1.17× | 2.80× |
| strings | 1.52 ms | 1.16 ms | 0.95 ms | 1.31× | 1.61× |
| strings-shuffled | 5.37 ms | 5.47 ms | 2.85 ms | 0.98× | 1.89× |
| deep-nesting | 0.94 ms | 0.85 ms | 0.53 ms | 1.12× | 1.77× |
| raw-pointers | 5.22 ms | 2.22 ms | 1.50 ms | 2.36× | 3.5× |
| hash-map | 0.26 ms | 0.14 ms | 0.16 ms | 1.87× | 1.67× |
| hash-map-strings | 1.12 ms | 0.73 ms | 0.54 ms | 1.52× | 2.07× |
| indexed-pods | 4.44 ms | 1.40 ms | 0.92 ms | 3.2× | 4.8× |
| ints-big-endian | 6.53 ms | 2.88 ms | 0.99 ms | 2.26× | 6.6× |
| wide-strings | 0.89 ms | 0.91 ms | 0.60 ms | 0.97× | 1.47× |
| rtree | 3.33 ms | 1.86 ms | 1.70 ms | 1.79× | 1.96× |
| rtree-file | 0.40 ms | 0.43 ms | 0.47 ms | 0.94× | 0.86× |

### Load

| Workload | Cista++ master C++17 | Wirebuf main C++17 | Wirebuf main C++26 | C++17 gain | C++26 gain |
|---|---:|---:|---:|---:|---:|
| pods | 290 ns | 280 ns | 281 ns | 1.04× | 1.03× |
| pods-big-endian | 3.13 ms | 3.13 ms | 2.74 ms | 1.00× | 1.14× |
| recs | 0.87 ms | 0.84 ms | 0.83 ms | 1.04× | 1.06× |
| recs-raw | 2.20 ms | 2.01 ms | 1.03 ms | 1.10× | 2.14× |
| forest | 0.83 ms | 0.75 ms | 0.27 ms | 1.11× | 3.0× |
| forest-deep-check | 1.75 ms | 1.61 ms | 0.27 ms | 1.08× | 6.4× |
| msg | 22 ns | 21 ns | 20 ns | 1.06× | 1.11× |
| msg-version | 423 ns | 21 ns | 21 ns | 20.0× | 20.4× |
| msg-version-integrity | 431 ns | 29 ns | 28 ns | 14.8× | 15.1× |
| msg-static-version | 22 ns | 21 ns | 21 ns | 1.03× | 1.05× |
| strings | 0.50 ms | 0.42 ms | 0.17 ms | 1.21× | 3.0× |
| strings-shuffled | 0.97 ms | 0.86 ms | 0.67 ms | 1.13× | 1.44× |
| deep-nesting | 0.23 ms | 0.20 ms | 0.12 ms | 1.16× | 1.98× |
| raw-pointers | 0.57 ms | 0.61 ms | 0.31 ms | 0.94× | 1.86× |
| hash-map | 0.15 ms | 0.01 ms | 0.01 ms | 10.6× | 10.4× |
| hash-map-strings | 0.47 ms | 0.37 ms | 0.22 ms | 1.29× | 2.15× |
| indexed-pods | 130 ns | 130 ns | 130 ns | 1.00× | 1.00× |
| ints-big-endian | 1.36 ms | 1.31 ms | 0.56 ms | 1.04× | 2.42× |
| wide-strings | 0.22 ms | 0.18 ms | 0.06 ms | 1.22× | 3.7× |
| rtree | 0.15 ms | 0.12 ms | 0.12 ms | 1.19× | 1.19× |

### Newer workloads

| Operation | Cista++ master C++17 | Wirebuf main C++17 | Wirebuf main C++26 | C++17 gain | C++26 gain |
|---|---:|---:|---:|---:|---:|
| recs-mmap save | 10.4 ms | 1.79 ms | 1.48 ms | 5.8× | 7.0× |
| nested-strings save | 7.76 ms | 7.66 ms | 1.84 ms | 1.01× | 4.2× |
| nested-strings load | 0.66 ms | 0.61 ms | 0.36 ms | 1.09× | 1.82× |
| nested-strings-shuffled save | 10.8 ms | 9.89 ms | 3.96 ms | 1.09× | 2.71× |
| nested-strings-shuffled load | 0.66 ms | 0.60 ms | 0.36 ms | 1.11× | 1.84× |
| raw-pointers-deep-check save | 3.92 ms | 2.20 ms | 1.49 ms | 1.78× | 2.63× |
| raw-pointers-deep-check load | 43.8 ms | 3.34 ms | 2.73 ms | 13.1× | 16.0× |
| one-pointer-deep-check save | 5.99 ms | 1.75 ms | 1.75 ms | 3.4× | 3.4× |
| one-pointer-deep-check load | 651 ns | 701 ns | 631 ns | 0.93× | 1.03× |
| indexed-vectors save | 34.4 ms | 8.45 ms | 7.68 ms | 4.1× | 4.5× |
| indexed-vectors load | 0.33 ms | 0.34 ms | 0.17 ms | 0.96× | 1.99× |
| indexed-vectors-in-turns save | 14.6 ms | 6.75 ms | 5.22 ms | 2.17× | 2.80× |
| indexed-vectors-in-turns load | 0.44 ms | 0.43 ms | 0.22 ms | 1.03× | 2.02× |
| bools save | 0.11 ms | 0.09 ms | 0.07 ms | 1.21× | 1.56× |
| bools load | 2.42 ms | 0.05 ms | 0.08 ms | 46.7× | 29.5× |
| padded-zero-padding save | 7.30 ms | 3.09 ms | 1.22 ms | 2.36× | 6.0× |
| padded-zero-padding load | 130 ns | 130 ns | 120 ns | 1.00× | 1.08× |

## 5. Compared with the original Cista++ master

The original Cista++ master is [`4d94489`](https://github.com/felixguendling/cista/commit/4d944895df53532dda89415d2ffbf3880001dad9)
(2026-12-23 19:54:29 UTC), the version that this work started from. Geometric mean of
the speedup in wall time over it, at `-O2`, with the same workloads left out as in
section 1:

| Build | Save | Load |
|---|---:|---:|
| original Cista++ master (`4d94489`) C++17 | 1.0× | 1.0× |
| improved Cista++ master (`b42da7b`) C++17 | 2.1× | 7.8× |
| Wirebuf main C++17 | 4.1× | 12× |
| Wirebuf main C++26, packs | 4.0× | 12× |
| Wirebuf main C++26, engine | 7.2× | 20× |

These are the averages in the README. The implementation document has the
[gain of each workload](cpp26-implementation.md#111-run-time) over `4d94489`. Saving an
`rtree` to a file took 194 ms with it, and takes 0.42 to 0.43 ms now.

These optimizations were in Wirebuf by 2026-12-27, and are in Cista++ `master` since
2026-12-30, in its own implementation. Some of them were limited to the reflection
engine there, and Cista++ `master` has them for every compiler:

- no second write or check for each element of a block that has been copied
- functions that throw are kept out of line
- objects are only recorded for pointers if there are pointers to resolve
- the members of a struct are visited without building tuples
- `rtree` nodes are saved to a file with few writes

In the other direction, Wirebuf has taken over from Cista++ `master` the forced inlining
of the functions that save and load, WYHASH as the default hash function, and shorter
range checks. This is why both are faster than either was before.

`4d94489` uses another hash function (FNV1A). This is part of the gain of
`msg-version-integrity`, `hash-map` and `hash-map-strings`.

## 6. Containers in memory

`tools/bench/containers.cc` measures the containers without saving or loading anything.
Time for one run at `-O2`, with the same number of operations in all builds:

| Operation | Cista++ master C++17 | Wirebuf main C++17 | Wirebuf main C++26 | C++17 gain | C++17 gain at `-O3` |
|---|---:|---:|---:|---:|---:|
| hash map: insert 200,000 entries | 4.11 ms | 3.42 ms | 3.46 ms | 1.20× | 1.05× |
| the same, in memory that is new for the process | 8.48 ms | 5.99 ms | 6.08 ms | 1.42× | 1.30× |
| the same, with `reserve()` where it exists | 2.34 ms | 1.84 ms | 1.76 ms | 1.27× | 1.02× |
| copy this hash map | 7.61 ms | 0.13 ms | 0.12 ms | 59.9× | 54.5× |
| 200,000 searches that find an entry | 1.02 ms | 0.97 ms | 0.92 ms | 1.06× | 1.08× |
| 200,000 searches that find nothing | 1.45 ms | 1.47 ms | 1.43 ms | 0.98× | 1.00× |
| 1,000,000 times insert and erase, 1,000 entries | 13.7 ms | 13.5 ms | 13.3 ms | 1.02× | 1.02× |
| the same with 150,000 entries | 32.6 ms | 27.9 ms | 27.9 ms | 1.17× | 1.12× |
| erase and insert 50,000 entries, 10 times | 10.0 ms | 9.22 ms | 9.13 ms | 1.09× | 1.00× |
| the same with 150,000 entries | 45.8 ms | 36.7 ms | 37.0 ms | 1.25× | 1.13× |
| copy a hash map with deleted entries | 10.3 ms | 1.05 ms | 1.08 ms | 9.9× | 9.0× |
| hash map with 100,000 strings as keys: copy | 12.4 ms | 4.30 ms | 4.32 ms | 2.89× | 3.1× |
| 100,000 searches with long strings | 5.12 ms | 2.32 ms | 2.35 ms | 2.21× | 2.29× |
| the same with short strings | 2.38 ms | 1.72 ms | 1.82 ms | 1.39× | 1.39× |
| the same with a `cista::string` | 1.90 ms | 1.42 ms | 1.47 ms | 1.34× | 1.31× |
| compare 1,000,000 short strings | 5.58 ms | 0.84 ms | 0.84 ms | 6.7× | 7.0× |
| `size()` of 1,000,000 short strings | 2.11 ms | 0.62 ms | 0.63 ms | 3.4× | 3.2× |
| sort 20,000 short strings | 2.24 ms | 1.27 ms | 1.33 ms | 1.77× | 1.69× |
| `push_back()` of 2,000,000 numbers, new memory | 12.4 ms | 4.90 ms | 4.93 ms | 2.53× | 2.58× |
| erase the first element, 2,000,000 moves | 0.49 ms | 0.14 ms | 0.14 ms | 3.5× | 3.5× |
| compare two vectors of 500,000 structs | 0.34 ms | 0.33 ms | 0.18 ms | 1.01× | 1.02× |
| the same, structs with an `operator==` | 0.33 ms | 0.33 ms | 0.33 ms | 1.00× | 1.00× |
| count bits in a `bitvec`, 100,000 times 64 bits | 0.23 ms | 0.10 ms | 0.10 ms | 2.38× | 3.8× |
| visit the set bits of a `bitset` | 1.86 ms | 0.11 ms | 0.10 ms | 17.7× | 17.8× |
| `rtree`: insert 200,000 points | 26.2 ms | 15.6 ms | 15.8 ms | 1.69× | 1.67× |
| 100,000 searches, about 20 results each | 80.0 ms | 25.1 ms | 24.8 ms | 3.2× | 3.2× |
| 100,000 searches for a point | 25.8 ms | 13.2 ms | 13.5 ms | 1.96× | 2.02× |
| the same, stop at the first result | 12.4 ms | 8.81 ms | 8.66 ms | 1.41× | 1.67× |
| the same, if every entry is a result | 0.87 ms | 0.88 ms | 0.86 ms | 0.99× | 1.88× |
| delete 50,000 points | 11.2 ms | 8.31 ms | 8.44 ms | 1.35× | 1.47× |

- These gains are not in the averages of section 1, which are only for saving and loading.
- Reflection hardly matters here: it only helps when vectors of structs are compared.
- Cista++ `master` has no `reserve()` for hash maps, so its map grows in the third row, too.
- The containers of `b8bcb1e` are about as fast as those of Cista++ `master`, within 4% at
  `-O2`. So the gains are also the ones over the version before.
- `rtree`: with `float` and two dimensions, rectangles are compared with SSE. If a search
  stops at the first result, it executes more instructions than before, but needs less time.
- Copying a hash map no longer inserts every entry again. The entries stay in their slots,
  and plain ones are copied as one block.

## 7. Compared with the version before

`b8bcb1e` is the version that the last edition of this report measured. Saving and loading
at `-O2`, where the time has changed:

| Operation | C++17 before | C++17 | Gain | C++26 before | C++26 | Gain |
|---|---:|---:|---:|---:|---:|---:|
| raw-pointers-deep-check load | 42.0 ms | 3.28 ms | 12.8× | 41.5 ms | 3.07 ms | 13.5× |
| bools load | 2.50 ms | 0.05 ms | 47.6× | 0.80 ms | 0.05 ms | 15.4× |
| bools save | 0.14 ms | 0.12 ms | 1.21× | 0.12 ms | 0.07 ms | 1.71× |
| recs-mmap save | 10.2 ms | 1.81 ms | 5.6× | 10.5 ms | 1.49 ms | 7.0× |
| indexed-vectors save | 31.5 ms | 7.94 ms | 4.0× | 33.5 ms | 8.61 ms | 3.9× |
| indexed-vectors-in-turns save | 12.5 ms | 6.65 ms | 1.88× | 13.0 ms | 5.68 ms | 2.29× |
| nested-strings save | 6.44 ms | 7.28 ms | 0.88× | 5.33 ms | 1.83 ms | 2.91× |
| nested-strings-shuffled save | 9.29 ms | 9.28 ms | 1.00× | 6.31 ms | 4.02 ms | 1.57× |
| padded-zero-padding save | 4.23 ms | 3.14 ms | 1.35× | 3.03 ms | 1.24 ms | 2.45× |
| recs-file save | 2.02 ms | 1.49 ms | 1.35× | 1.94 ms | 1.47 ms | 1.32× |
| ints-big-endian load | 1.36 ms | 1.37 ms | 0.99× | 0.68 ms | 0.57 ms | 1.20× |

- In C++17, nothing has changed for `nested-strings`. The best times differ by 13%, but the
  medians are 8.1 ms before and 7.8 ms now.
- **Everything else takes as long as before.** Of the other operations, a few differ by up to
  14% in one of the builds, in both directions, with about the same number of
  instructions.
- **These differences depend on where the compiler puts the code.** The largest ones were
  measured again, with all functions aligned to 64 bytes (`-falign-functions=64`). Loading
  `recs` in C++17 took 0.88 ms before and 0.98 ms now, but 1.05 and 1.01 ms with the
  alignment. Saving `deep-nesting` with reflection took 0.505 and 0.535 ms, and 0.506 and
  0.509 ms with the alignment.
- **Compiling takes a little longer** (section 8).

## 8. Compile time and code size

One file with 30 generated structs with 50 to 80 members each
(`tools/bench/wide_structs.py`). "G" is 10⁹ instructions.

### Saving and loading, `-O2`

| Build | CPU time | Peak memory | Compiler instructions | Code size |
|---|---:|---:|---:|---:|
| Cista++ master C++17 | 13.4 s | 670 MB | 115.1 G | 359 kB |
| Cista++ master C++26 | 14.8 s | 780 MB | 124.0 G | 395 kB |
| Wirebuf main C++17 | 4.8 s | 519 MB | 35.5 G | 98 kB |
| Wirebuf main C++26, packs | 4.8 s | 479 MB | 32.8 G | 94 kB |
| Wirebuf main C++26, engine | 5.0 s | 447 MB | 37.9 G | 94 kB |
| Wirebuf before C++17 | 4.5 s | 527 MB | 33.7 G | 89 kB |
| Wirebuf before C++26, engine | 4.8 s | 431 MB | 37.4 G | 93 kB |
| Cista++ master C++17, Clang | 5.8 s | 380 MB | 48.4 G | 317 kB |
| Wirebuf main C++17, Clang | 3.8 s | 307 MB | 28.4 G | 113 kB |

### Saving and loading, `-O0`

| Build | CPU time | Peak memory | Compiler instructions | Code size |
|---|---:|---:|---:|---:|
| Cista++ master C++17 | 9.8 s | 1,259 MB | 89.0 G | 3,242 kB |
| Cista++ master C++26 | 10.9 s | 1,314 MB | 94.7 G | 3,304 kB |
| Wirebuf main C++17 | 7.0 s | 981 MB | 60.1 G | 1,928 kB |
| Wirebuf main C++26, packs | 6.0 s | 802 MB | 48.8 G | 1,682 kB |
| Wirebuf main C++26, engine | 3.6 s | 414 MB | 27.0 G | 234 kB |
| Cista++ master C++17, Clang | 4.5 s | 834 MB | 40.0 G | 3,579 kB |
| Wirebuf main C++17, Clang | 3.9 s | 726 MB | 33.8 G | 2,118 kB |

In structs with more than 16 members, the code for a member is not forced into
the function for the struct. This is what keeps these times low.

### Type hashes only, `-O2`

| Build | CPU time | Peak memory | Compiler instructions | Code size |
|---|---:|---:|---:|---:|
| Cista++ master C++17 | 2.7 s | 340 MB | 24.9 G | 64 kB |
| Cista++ master C++26 | 3.6 s | 398 MB | 30.0 G | 64 kB |
| Wirebuf main C++17 | 1.3 s | 282 MB | 9.6 G | 11 kB |
| Wirebuf main C++26, packs | 1.9 s | 363 MB | 11.6 G | 11 kB |
| Wirebuf main C++26, engine | 2.3 s | 360 MB | 16.2 G | 11 kB |
| Cista++ master C++17, Clang | 2.4 s | 288 MB | 20.0 G | 173 kB |
| Wirebuf main C++17, Clang | 1.4 s | 200 MB | 9.2 G | 42 kB |

GCC computes the hashes while it compiles, so the code only returns constants.
Clang computes each hash once at run time, from tables that the code size does
not include.

`WITH_VERSION` makes saving these structs 1.0 G more expensive to compile in
C++17, and 1.7 G with reflection. On Cista++ `master` it is 11.8 G (GCC, `-O2`).

### Only including the header, `-O2`

| Build | CPU time | Peak memory |
|---|---:|---:|
| Cista++ master C++17 | 0.67 s | 182 MB |
| Cista++ master C++26 | 1.28 s | 298 MB |
| Wirebuf main C++17 | 0.80 s | 207 MB |
| Wirebuf main C++26, packs | 1.36 s | 320 MB |
| Wirebuf main C++26, engine | 1.72 s | 346 MB |
| Wirebuf before C++17 | 0.73 s | 196 MB |
| Wirebuf before C++26, engine | 1.50 s | 337 MB |

Most of the extra time in C++26 comes from the larger standard headers:
Cista++ `master` has it as well.

Compared with the version before, the header takes 0.07 s longer in C++17 and 0.2 s longer
with reflection. Saving and loading the wide structs needs 5% more compiler instructions
in C++17 and 1% more with reflection, and the code is 11% and 1% larger.

## 9. Method

| | |
|---|---|
| CPU | AMD Ryzen 7 7840HS, 16 threads, `performance` governor |
| System | Linux 7.0 |
| Compiler | GCC 16.2.0, `-DNDEBUG`; Clang 23.1.2 where noted |
| Run time | `tools/bench/runtime.cc` and `tools/bench/containers.cc`, the same files for all builds, pinned to one core |
| Repetitions | builds interleaved, each round in random order; 11 rounds of 2 runs at `-O2` and 16 at `-O3`, until no average changed by more than 1% over 3 rounds; 15 rounds of 5 runs for the containers; best time counts; the Clang builds are part of the same rounds, and so are `b8bcb1e` and, at `-O2`, `4d94489` |
| Variation | the slowest round was 10% above the best in the median row, and up to 1.7× the best in 95% of the rows; the second-best round was 0.8% above it, and up to 11% in 99% of the rows (without the constant-time loads and `rtree-file`) |

Limits:

- One machine. Clang was measured only in C++17, MSVC not at all.
- The machine was a desktop in use, not idle (load 4, with 16 threads). Read differences
  in wall time below about 10% as equal, and use the instruction counts there.
- Compile times are single runs, one at a time. Only including the header was measured
  five times (median).
- Cista++ `master` saves what deleted `rtree` entries have left behind. The workloads
  clear it before saving, so that all builds write the same bytes.

Workloads:

| Workload | Data |
|---|---|
| pods | vector of 2,000,000 plain structs of 40 bytes |
| pods-big-endian | the same, saved as big endian |
| recs | 300,000 structs with a string, a vector and nested structs |
| recs-new-buffer, recs-raw | the same with a new buffer each time, and with `cista::raw` |
| recs-file | 30,000 of them, saved to a file |
| forest | 500,000 `unique_ptr`s to small structs |
| forest-deep-check | the same with `DEEP_CHECK` |
| msg | one small message with a string |
| msg-new-buffer | the same with a new buffer each time |
| msg-version, -integrity, -static-version | `msg` with a type hash, a checksum or a static type hash |
| strings | 300,000 strings, a third of them short |
| strings-shuffled | the same in random order, so their characters are scattered in memory |
| deep-nesting | 20,000 structs with vectors in three levels |
| raw-pointers | graph of 100,000 nodes with two edges each |
| hash-map | 200,000 entries, integer to plain struct |
| hash-map-strings | 100,000 entries, string to integer |
| indexed-pods | vector of 500,000 `cista::indexed` structs |
| ints-big-endian | vector of 5,000,000 integers, saved as big endian |
| wide-strings | 100,000 UTF-16 strings |
| rtree | 500,000 integers with coordinates, a third of them deleted again |
| rtree-file | the same with 50,000, saved to a file |
| recs-mmap | 30,000 of the structs in `recs`, saved to a mapped file |
| nested-strings | 60,000 structs with a vector of 4 strings each, whose characters are scattered in memory |
| nested-strings-shuffled | the same with the structs in random order |
| raw-pointers-deep-check | graph of 100,000 nodes in 16 layers, with `DEEP_CHECK` |
| one-pointer-deep-check | vector of 4,000,000 integers and one pointer, with `DEEP_CHECK` |
| indexed-vectors | 300,000 pointers into 30,000 indexed vectors, in random order |
| indexed-vectors-in-turns | 30,000 structs, each with an indexed vector and 10 pointers into it and older ones |
| bools | vector of 4,000,000 bools |
| padded-zero-padding | vector of 1,000,000 structs with padding, which is set to zero |

## 10. How to reproduce

Run from a checkout of commit `4070bc2` of Wirebuf. Cista++ has no such benchmark, so its
headers are compiled with the benchmark of Wirebuf.

```sh
tmp=$(mktemp -d)
git archive b42da7b include | tar x -C "$tmp"
b=tools/bench/runtime.cc

g++-16 -std=c++17 -O2 -DNDEBUG -I"$tmp/include" $b -o "$tmp/cista17"
g++-16 -std=c++17 -O2 -DNDEBUG -Iinclude $b -o "$tmp/wirebuf17"
g++-16 -std=c++26 -freflection -O2 -DNDEBUG -Iinclude $b -o "$tmp/wirebuf26"

for x in cista17 wirebuf17 wirebuf26; do
  taskset -c 6 "$tmp/$x" --runs 3 > "$tmp/$x.txt"
done
python3 tools/bench/compare.py --baseline "$tmp/cista17.txt" \
  --exceptions tools/bench/exceptions.txt \
  "$tmp/wirebuf17.txt" "$tmp/wirebuf26.txt"

# The containers, without saving and loading
c=tools/bench/containers.cc
g++-16 -std=c++17 -O2 -DNDEBUG -I"$tmp/include" $c -o "$tmp/containers-cista17"
g++-16 -std=c++17 -O2 -DNDEBUG -Iinclude $c -o "$tmp/containers-wirebuf17"
for x in cista17 wirebuf17; do taskset -c 6 "$tmp/containers-$x" --runs 5; done

python3 tools/bench/wide_structs.py --cxx g++-16 --std c++17 --opt=-O2 \
  --op serialize+deserialize --perf --include "$tmp/include"
```

The numbers of "Big-endian numbers in detail" are from this program. Compile it
like the benchmark above, with the flags of the table, and pass the number of
saves (20):

```cpp
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>

#include "cista/containers/vector.h"
#include "cista/serialization.h"

int main(int, char** argv) {
  auto const saves = std::atoi(argv[1]);
  auto v = cista::offset::vector<std::uint32_t>{};
  v.resize(5'000'000U);
  for (auto i = 0U; i != v.size(); ++i) {
    v[i] = i * 2654435761U;
  }
  auto best = 1e9;
  auto sum = 0U;
  for (auto i = 0; i != saves; ++i) {
    auto const start = std::chrono::steady_clock::now();
    auto b = cista::buf<cista::byte_buf>{};
    b.reserve(v.size() * 4U + 64U);
    cista::serialize<cista::mode::SERIALIZE_BIG_ENDIAN>(b, v);
    auto const end = std::chrono::steady_clock::now();
    sum += b[20U];
    auto const ms = std::chrono::duration<double, std::milli>(end - start);
    best = ms.count() < best ? ms.count() : best;
  }
  std::printf("%.2f ms (%u)\n", best, sum);
}
```
