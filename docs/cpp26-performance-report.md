# Performance: Cista++ master vs Wirebuf main

Run time, instruction counts and compile time of Cista++ and of Wirebuf, its fork with
C++26 reflection. Measured on 2027-01-01.

**"Wirebuf main" means its `main` branch at commit `d0a162d`.** It includes everything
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
commit `29383e9`, with a benchmark that also timed a copy of the output. Do not compare
their numbers with these.

| Build | Source | Compiler flags |
|---|---|---|
| original Cista++ master C++17 | `master` of Cista++ (`4d94489`) | `-std=c++17` |
| Cista++ master C++17 | improved `master` of Cista++ (`b42da7b`) | `-std=c++17` |
| Wirebuf main C++17 | `main` of Wirebuf (`d0a162d`), with `b42da7b` merged | `-std=c++17` |
| Wirebuf main C++26 | the same | `-std=c++26 -freflection` |

The compiler is GCC 16, except where a build is marked "Clang". All builds use
their default hash function: FNV1A in the original Cista++ master, WYHASH in the others.

## 1. Summary

- **Over the original Cista++ master, at `-O2`:** saving is 7.2× and loading 20× as
  fast with reflection, and 4.0× and 12× in C++17. The improved Cista++ master
  reaches 2.0× and 7.6× (section 5). All other numbers in this summary compare with
  the improved Cista++ master.
- **C++26 with reflection:** at `-O2`, saving is 3.5× and loading 2.62× as fast as
  on Cista++ `master` (geometric means). Without the messages with a type hash it is
  2.74× and 2.05×.
- **C++17:** 1.95× and 1.57×. Without the messages with a type hash it is 1.52×
  and 1.16×.
- **Messages with `WITH_VERSION` are 15× to 31× as fast** in C++17, and 15× to 75× with
  reflection: the type hash is a constant and no longer computed for each message.
- **Where reflection helps most**, compared with Wirebuf in C++17: loading `forest` with
  `DEEP_CHECK` (6.1×), saving `recs` to a new buffer (4.5×), loading `wide-strings`
  (3.2×) and `strings` (3.1×), saving big-endian data (3.0×), and loading `forest` (2.8×).
- **Saving many small objects to a file** (`recs-file`) takes 2 ms instead of 495 ms.
- **Some results are slower than on Cista++ `master`:**
  - Loading `recs` takes 8% longer without reflection at `-O2` and 31% longer at `-O3`,
    with fewer instructions. With reflection it is faster than on Cista++ `master`.
  - Without reflection at `-O3`, saving `deep-nesting` takes 13% longer and
    `strings-shuffled` 11%.
  - Saving an `rtree` to a file takes 0.04 ms longer in C++17. Wirebuf `main` clears
    deleted entries, so that they do not reach the file; Cista++ `master` writes them.
    Saving to memory is 1.8× as fast.
- **The output did not change:** the improved Cista++ `master` and every build of Wirebuf
  write byte-identical buffers for all 24 workloads.
- **Compiling wide structs** is 2.7× as fast with reflection and 2.9× as fast in
  C++17 (`-O2`).
- **A file that uses type hashes** compiles 2.3× as fast in C++17 and 1.2× as
  fast with reflection.

One cost remains: including the header takes about twice as long in C++26 as in
C++17. It does on Cista++ `master`, too.

Geometric mean of the speedup in wall time over the improved Cista++ `master` in C++17:

| Build | Save, `-O2` | Load, `-O2` | Save, `-O3` | Load, `-O3` |
|---|---:|---:|---:|---:|
| Cista++ master C++26 | 1.05× | 1.02× | 1.09× | 1.05× |
| Wirebuf main C++17 | 1.95× | 1.57× | 1.97× | 1.66× |
| Wirebuf main C++26, packs | 1.94× | 1.59× | 2.01× | 1.65× |
| Wirebuf main C++26, engine | 3.5× | 2.62× | 3.6× | 2.73× |
| Wirebuf main C++17, Clang | 1.86× | 1.79× | 1.86× | 1.78× |

The same without `msg-version` and `msg-version-integrity`:

| Build | Save, `-O2` | Load, `-O2` | Save, `-O3` | Load, `-O3` |
|---|---:|---:|---:|---:|
| Cista++ master C++26 | 1.02× | 0.99× | 1.04× | 1.00× |
| Wirebuf main C++17 | 1.52× | 1.16× | 1.54× | 1.24× |
| Wirebuf main C++26, packs | 1.51× | 1.17× | 1.58× | 1.23× |
| Wirebuf main C++26, engine | 2.74× | 2.05× | 2.78× | 2.15× |
| Wirebuf main C++17, Clang | 1.46× | 1.36× | 1.45× | 1.36× |

"Packs" is the C++26 build without `-freflection`. The Clang row compares with
Cista++ `master` C++17 compiled by Clang. The load columns leave out `pods` and
`indexed-pods`, which every build loads in constant time. The save columns leave
out `recs-file` and `rtree-file`, the workloads that save to a file.

## 2. Wall time at `-O2`

Time for one operation on the whole data set; "gain" is Cista++ `master` C++17 divided
by the build. Section 7 describes the workloads.

### Save

| Workload | Cista++ master C++17 | Wirebuf main C++17 | Wirebuf main C++26 | C++17 gain | C++26 gain |
|---|---:|---:|---:|---:|---:|
| pods | 15.1 ms | 4.49 ms | 4.46 ms | 3.4× | 3.4× |
| pods-big-endian | 23.2 ms | 12.9 ms | 4.36 ms | 1.80× | 5.3× |
| recs | 10.4 ms | 5.77 ms | 3.55 ms | 1.80× | 2.93× |
| recs-new-buffer | 29.8 ms | 29.0 ms | 6.48 ms | 1.03× | 4.6× |
| recs-file | 495 ms | 1.96 ms | 1.93 ms | 253× | 257× |
| recs-raw | 10.3 ms | 5.71 ms | 3.61 ms | 1.80× | 2.85× |
| forest | 4.22 ms | 3.52 ms | 1.47 ms | 1.20× | 2.87× |
| forest-deep-check | 4.17 ms | 3.50 ms | 1.54 ms | 1.19× | 2.70× |
| msg | 12 ns | 11 ns | 5 ns | 1.11× | 2.48× |
| msg-new-buffer | 32 ns | 32 ns | 15 ns | 1.00× | 2.07× |
| msg-version | 450 ns | 15 ns | 6 ns | 30.8× | 75.0× |
| msg-version-integrity | 450 ns | 24 ns | 16 ns | 18.5× | 28.8× |
| msg-static-version | 16 ns | 14 ns | 6 ns | 1.14× | 2.77× |
| strings | 1.58 ms | 1.17 ms | 0.86 ms | 1.35× | 1.84× |
| strings-shuffled | 5.24 ms | 5.18 ms | 2.87 ms | 1.01× | 1.82× |
| deep-nesting | 1.05 ms | 0.97 ms | 0.52 ms | 1.08× | 2.02× |
| raw-pointers | 4.89 ms | 2.32 ms | 1.45 ms | 2.11× | 3.4× |
| hash-map | 0.29 ms | 0.13 ms | 0.15 ms | 2.12× | 1.95× |
| hash-map-strings | 1.09 ms | 0.80 ms | 0.54 ms | 1.37× | 2.03× |
| indexed-pods | 4.29 ms | 1.35 ms | 0.94 ms | 3.2× | 4.6× |
| ints-big-endian | 6.35 ms | 2.87 ms | 0.96 ms | 2.22× | 6.6× |
| wide-strings | 0.91 ms | 0.90 ms | 0.61 ms | 1.00× | 1.48× |
| rtree | 3.15 ms | 1.79 ms | 1.72 ms | 1.76× | 1.83× |
| rtree-file | 0.44 ms | 0.49 ms | 0.44 ms | 0.91× | 1.02× |

### Load

| Workload | Cista++ master C++17 | Wirebuf main C++17 | Wirebuf main C++26 | C++17 gain | C++26 gain |
|---|---:|---:|---:|---:|---:|
| pods | 290 ns | 290 ns | 280 ns | 1.00× | 1.04× |
| pods-big-endian | 3.03 ms | 3.08 ms | 2.63 ms | 0.98× | 1.15× |
| recs | 0.93 ms | 1.00 ms | 0.81 ms | 0.93× | 1.15× |
| recs-raw | 2.10 ms | 2.20 ms | 1.03 ms | 0.95× | 2.04× |
| forest | 0.86 ms | 0.78 ms | 0.28 ms | 1.09× | 3.1× |
| forest-deep-check | 1.80 ms | 1.64 ms | 0.27 ms | 1.10× | 6.7× |
| msg | 22 ns | 22 ns | 20 ns | 1.00× | 1.08× |
| msg-version | 482 ns | 22 ns | 21 ns | 21.9× | 23.2× |
| msg-version-integrity | 471 ns | 32 ns | 31 ns | 14.6× | 15.2× |
| msg-static-version | 22 ns | 22 ns | 21 ns | 1.00× | 1.08× |
| strings | 0.50 ms | 0.46 ms | 0.15 ms | 1.09× | 3.4× |
| strings-shuffled | 0.94 ms | 0.94 ms | 0.64 ms | 0.99× | 1.47× |
| deep-nesting | 0.25 ms | 0.22 ms | 0.12 ms | 1.09× | 2.05× |
| raw-pointers | 0.69 ms | 0.60 ms | 0.33 ms | 1.16× | 2.09× |
| hash-map | 0.15 ms | 0.03 ms | 0.03 ms | 4.6× | 4.5× |
| hash-map-strings | 0.48 ms | 0.41 ms | 0.25 ms | 1.17× | 1.90× |
| indexed-pods | 130 ns | 50 ns | 180 ns | 2.60× | 0.72× |
| ints-big-endian | 1.36 ms | 1.31 ms | 0.57 ms | 1.04× | 2.41× |
| wide-strings | 0.23 ms | 0.20 ms | 0.06 ms | 1.14× | 3.6× |
| rtree | 0.13 ms | 0.12 ms | 0.14 ms | 1.13× | 0.93× |

- The `msg` rows measure one small message. Each load is timed on its own, so
  about 20 ns of the time is the clock, and the real gain is larger than shown.
- `pods` and `indexed-pods` load in constant time. Their load times are single
  events of 50 to 300 ns and vary by more than a factor of 2: only the
  instruction counts can be compared.
- Saving goes to a buffer that is used again, except in the workloads whose names end in
  `-new-buffer` and `-file`. The time does not include a copy of the output.
- `rtree` nodes are saved in blocks of 1 MiB, from copies in which deleted
  entries are cleared.

### Big-endian numbers in detail

The compiler flags matter for big-endian numbers. A separate program saves a vector of
5,000,000 integers into a new buffer with reserved memory:

| Compiler flags | Build | Instructions per integer | Time | Gain |
|---|---|---:|---:|---:|
| `-O2` | Cista++ master C++17 | 14.4 | 4.07 ms |  |
|  | Wirebuf main C++17 | 8.9 | 2.40 ms | 1.70× |
|  | Wirebuf main C++26 | 0.8 | 0.87 ms | 4.7× |
| `-O2 -mssse3` | Cista++ master C++17 | 14.4 | 4.10 ms |  |
|  | Wirebuf main C++17 | 3.0 | 1.89 ms | 2.17× |
|  | Wirebuf main C++26 | 0.8 | 0.87 ms | 4.7× |
| `-O3 -march=native` | Cista++ master C++17 | 15.4 | 4.39 ms |  |
|  | Wirebuf main C++17 | 0.7 | 1.82 ms | 2.41× |
|  | Wirebuf main C++26 | 0.8 | 0.87 ms | 5.0× |

- Cista++ `master` writes each converted number on its own, and checks the bounds of the
  buffer every time. The flags do not help it.
- Wirebuf `main` in C++17 converts 64 numbers in a local array and writes them with one
  check. The loop over these 64 numbers has no other exit, so the compiler can convert
  several numbers at once if SSSE3 or newer is allowed.
- With reflection, one instruction converts 32 bytes, and the result goes directly to the
  buffer. The program checks at run time if the processor has AVX2, so this needs no
  flags. It works for structs of numbers, too: see `pods-big-endian`.

Best of 8 rounds of 20 saves each, in random order. The slowest round was at most
23% above the best. Section 8 has the program.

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
| recs-file | 119.1 M | 9.3 M | 9.5 M | 12.8× | 12.5× |
| recs-raw | 58.8 M | 56.0 M | 37.4 M | 1.05× | 1.57× |
| forest | 71.7 M | 68.9 M | 26.7 M | 1.04× | 2.69× |
| forest-deep-check | 71.7 M | 68.9 M | 26.7 M | 1.04× | 2.69× |
| msg | 237 | 246 | 111 | 0.96× | 2.14× |
| msg-new-buffer | 691 | 700 | 312 | 0.99× | 2.21× |
| msg-version | 7,337 | 305 | 126 | 24.1× | 58.2× |
| msg-version-integrity | 7,593 | 558 | 323 | 13.6× | 23.5× |
| msg-static-version | 292 | 305 | 126 | 0.96× | 2.32× |
| strings | 22.2 M | 22.4 M | 18.4 M | 0.99× | 1.21× |
| strings-shuffled | 22.2 M | 22.4 M | 20.4 M | 0.99× | 1.09× |
| deep-nesting | 18.4 M | 17.0 M | 12.4 M | 1.08× | 1.48× |
| raw-pointers | 67.6 M | 46.5 M | 29.5 M | 1.45× | 2.29× |
| hash-map | 307,737 | 296,044 | 295,556 | 1.04× | 1.04× |
| hash-map-strings | 13.2 M | 12.9 M | 7.2 M | 1.03× | 1.85× |
| indexed-pods | 8.3 M | 7.9 M | 934,951 | 1.04× | 8.8× |
| ints-big-endian | 71.4 M | 44.6 M | 3.8 M | 1.60× | 19.0× |
| wide-strings | 11.9 M | 12.4 M | 8.6 M | 0.95× | 1.38× |
| rtree | 1.3 M | 2.2 M | 2.2 M | 0.59× | 0.59× |
| rtree-file | 6,731 | 224,189 | 224,065 | 0.03× | 0.03× |

### Load

| Workload | Cista++ master C++17 | Wirebuf main C++17 | Wirebuf main C++26 | C++17 gain | C++26 gain |
|---|---:|---:|---:|---:|---:|
| pods | 358 | 314 | 290 | 1.14× | 1.23× |
| pods-big-endian | 54.0 M | 54.0 M | 9.5 M | 1.00× | 5.7× |
| recs | 25.2 M | 24.2 M | 8.9 M | 1.04× | 2.85× |
| recs-raw | 52.1 M | 50.1 M | 24.8 M | 1.04× | 2.10× |
| forest | 20.5 M | 19.5 M | 7.5 M | 1.05× | 2.73× |
| forest-deep-check | 42.0 M | 40.0 M | 7.5 M | 1.05× | 5.6× |
| msg | 351 | 349 | 288 | 1.01× | 1.22× |
| msg-version | 7,404 | 359 | 290 | 20.6× | 25.5× |
| msg-version-integrity | 7,595 | 549 | 493 | 13.8× | 15.4× |
| msg-static-version | 361 | 359 | 290 | 1.01× | 1.24× |
| strings | 12.8 M | 12.4 M | 4.6 M | 1.03× | 2.78× |
| strings-shuffled | 12.8 M | 12.4 M | 4.6 M | 1.03× | 2.78× |
| deep-nesting | 7.1 M | 6.4 M | 3.3 M | 1.10× | 2.13× |
| raw-pointers | 19.0 M | 17.1 M | 10.7 M | 1.11× | 1.78× |
| hash-map | 3.8 M | 792,864 | 792,846 | 4.8× | 4.8× |
| hash-map-strings | 7.5 M | 7.8 M | 3.4 M | 0.95× | 2.18× |
| indexed-pods | 358 | 314 | 290 | 1.14× | 1.23× |
| ints-big-endian | 30.0 M | 30.0 M | 3.8 M | 1.00× | 8.0× |
| wide-strings | 5.9 M | 5.5 M | 1.9 M | 1.07× | 3.1× |
| rtree | 320,255 | 618,719 | 618,707 | 0.52× | 0.52× |

- Loading an `rtree` executes more instructions, because Wirebuf `main` also
  checks that the tree is consistent. The time is about the same.
- Saving an `rtree` does, too, because deleted entries are cleared. It takes less time.
- Loading `hash-map-strings` executes 5% to 6% more instructions without reflection, but
  takes less time.
- In `rtree-file`, Cista++ `master` writes all nodes with one call, so the program itself
  has next to nothing to do.

## 4. Wall time at `-O3`

### Save

| Workload | Cista++ master C++17 | Wirebuf main C++17 | Wirebuf main C++26 | C++17 gain | C++26 gain |
|---|---:|---:|---:|---:|---:|
| pods | 15.2 ms | 4.51 ms | 4.52 ms | 3.4× | 3.4× |
| pods-big-endian | 23.4 ms | 13.0 ms | 4.37 ms | 1.79× | 5.3× |
| recs | 10.2 ms | 5.57 ms | 3.57 ms | 1.83× | 2.86× |
| recs-new-buffer | 29.2 ms | 28.9 ms | 6.36 ms | 1.01× | 4.6× |
| recs-file | 497 ms | 1.97 ms | 2.01 ms | 252× | 247× |
| recs-raw | 10.0 ms | 5.55 ms | 3.65 ms | 1.81× | 2.75× |
| forest | 4.69 ms | 3.12 ms | 1.49 ms | 1.50× | 3.1× |
| forest-deep-check | 4.70 ms | 3.27 ms | 1.52 ms | 1.43× | 3.1× |
| msg | 13 ns | 11 ns | 4 ns | 1.21× | 3.2× |
| msg-new-buffer | 33 ns | 31 ns | 16 ns | 1.07× | 2.13× |
| msg-version | 421 ns | 15 ns | 6 ns | 27.9× | 69.0× |
| msg-version-integrity | 423 ns | 24 ns | 13 ns | 18.0× | 32.5× |
| msg-static-version | 15 ns | 14 ns | 5 ns | 1.08× | 2.83× |
| strings | 1.50 ms | 1.20 ms | 0.86 ms | 1.25× | 1.75× |
| strings-shuffled | 5.41 ms | 5.99 ms | 2.73 ms | 0.90× | 1.98× |
| deep-nesting | 0.88 ms | 1.00 ms | 0.56 ms | 0.88× | 1.57× |
| raw-pointers | 5.14 ms | 2.23 ms | 1.53 ms | 2.30× | 3.4× |
| hash-map | 0.28 ms | 0.13 ms | 0.15 ms | 2.13× | 1.83× |
| hash-map-strings | 1.11 ms | 0.72 ms | 0.52 ms | 1.54× | 2.13× |
| indexed-pods | 4.35 ms | 1.35 ms | 0.94 ms | 3.2× | 4.6× |
| ints-big-endian | 6.38 ms | 2.87 ms | 0.92 ms | 2.22× | 6.9× |
| wide-strings | 0.90 ms | 0.89 ms | 0.60 ms | 1.01× | 1.50× |
| rtree | 3.16 ms | 1.79 ms | 1.70 ms | 1.77× | 1.86× |
| rtree-file | 0.42 ms | 0.43 ms | 0.44 ms | 0.99× | 0.97× |

### Load

| Workload | Cista++ master C++17 | Wirebuf main C++17 | Wirebuf main C++26 | C++17 gain | C++26 gain |
|---|---:|---:|---:|---:|---:|
| pods | 290 ns | 290 ns | 290 ns | 1.00× | 1.00× |
| pods-big-endian | 3.11 ms | 3.06 ms | 2.67 ms | 1.02× | 1.16× |
| recs | 0.87 ms | 1.14 ms | 0.82 ms | 0.76× | 1.07× |
| recs-raw | 2.24 ms | 1.90 ms | 1.07 ms | 1.18× | 2.09× |
| forest | 0.85 ms | 0.76 ms | 0.27 ms | 1.12× | 3.1× |
| forest-deep-check | 1.74 ms | 1.61 ms | 0.28 ms | 1.08× | 6.3× |
| msg | 21 ns | 21 ns | 21 ns | 1.00× | 1.00× |
| msg-version | 448 ns | 22 ns | 21 ns | 20.7× | 21.6× |
| msg-version-integrity | 447 ns | 29 ns | 28 ns | 15.2× | 15.7× |
| msg-static-version | 22 ns | 21 ns | 21 ns | 1.02× | 1.05× |
| strings | 0.50 ms | 0.45 ms | 0.15 ms | 1.12× | 3.4× |
| strings-shuffled | 0.97 ms | 0.94 ms | 0.63 ms | 1.03× | 1.53× |
| deep-nesting | 0.23 ms | 0.19 ms | 0.12 ms | 1.18× | 1.93× |
| raw-pointers | 0.57 ms | 0.56 ms | 0.34 ms | 1.02× | 1.71× |
| hash-map | 0.15 ms | 0.01 ms | 0.01 ms | 10.5× | 10.2× |
| hash-map-strings | 0.49 ms | 0.37 ms | 0.22 ms | 1.32× | 2.18× |
| indexed-pods | 130 ns | 130 ns | 121 ns | 1.00× | 1.07× |
| ints-big-endian | 1.37 ms | 1.38 ms | 0.58 ms | 0.99× | 2.37× |
| wide-strings | 0.23 ms | 0.21 ms | 0.06 ms | 1.10× | 3.6× |
| rtree | 0.14 ms | 0.12 ms | 0.12 ms | 1.24× | 1.18× |

## 5. Compared with the original Cista++ master

The original Cista++ master is [`4d94489`](https://github.com/felixguendling/cista/commit/4d944895df53532dda89415d2ffbf3880001dad9)
(2026-12-23 19:54:29 UTC), the version that this work started from. Geometric mean of
the speedup in wall time over it, at `-O2`, with the same workloads left out as in
section 1:

| Build | Save | Load |
|---|---:|---:|
| original Cista++ master (`4d94489`) C++17 | 1.0× | 1.0× |
| improved Cista++ master (`b42da7b`) C++17 | 2.0× | 7.6× |
| Wirebuf main C++17 | 4.0× | 12× |
| Wirebuf main C++26, packs | 3.9× | 12× |
| Wirebuf main C++26, engine | 7.2× | 20× |

These are the averages in the README. The implementation document has the
[gain of each workload](cpp26-implementation.md#111-run-time) over `4d94489`. Saving an
`rtree` to a file took 193 ms with it, and takes 0.44 to 0.49 ms now.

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

## 6. Compile time and code size

One file with 30 generated structs with 50 to 80 members each
(`tools/bench/wide_structs.py`). "G" is 10⁹ instructions.

### Saving and loading, `-O2`

| Build | CPU time | Peak memory | Compiler instructions | Code size |
|---|---:|---:|---:|---:|
| Cista++ master C++17 | 13.3 s | 669 MB | 115.1 G | 359 kB |
| Cista++ master C++26 | 14.9 s | 777 MB | 123.9 G | 395 kB |
| Wirebuf main C++17 | 4.5 s | 526 MB | 33.8 G | 89 kB |
| Wirebuf main C++26, packs | 4.5 s | 479 MB | 31.0 G | 85 kB |
| Wirebuf main C++26, engine | 4.9 s | 431 MB | 37.4 G | 93 kB |
| Cista++ master C++17, Clang | 5.9 s | 382 MB | 48.4 G | 317 kB |
| Wirebuf main C++17, Clang | 3.5 s | 304 MB | 27.4 G | 106 kB |

### Saving and loading, `-O0`

| Build | CPU time | Peak memory | Compiler instructions | Code size |
|---|---:|---:|---:|---:|
| Cista++ master C++17 | 9.9 s | 1,260 MB | 89.1 G | 3,242 kB |
| Cista++ master C++26 | 10.8 s | 1,314 MB | 94.7 G | 3,304 kB |
| Wirebuf main C++17 | 7.0 s | 1,024 MB | 59.6 G | 1,902 kB |
| Wirebuf main C++26, packs | 5.8 s | 826 MB | 47.9 G | 1,655 kB |
| Wirebuf main C++26, engine | 3.5 s | 402 MB | 26.6 G | 234 kB |
| Cista++ master C++17, Clang | 4.5 s | 835 MB | 40.0 G | 3,579 kB |
| Wirebuf main C++17, Clang | 3.8 s | 723 MB | 33.3 G | 2,094 kB |

In structs with more than 16 members, the code for a member is not forced into
the function for the struct. This is what keeps these times low.

### Type hashes only, `-O2`

| Build | CPU time | Peak memory | Compiler instructions | Code size |
|---|---:|---:|---:|---:|
| Cista++ master C++17 | 2.7 s | 340 MB | 24.8 G | 64 kB |
| Cista++ master C++26 | 3.6 s | 398 MB | 30.0 G | 64 kB |
| Wirebuf main C++17 | 1.2 s | 271 MB | 9.3 G | 11 kB |
| Wirebuf main C++26, packs | 1.6 s | 353 MB | 10.7 G | 11 kB |
| Wirebuf main C++26, engine | 2.4 s | 360 MB | 15.8 G | 11 kB |
| Cista++ master C++17, Clang | 2.4 s | 288 MB | 19.9 G | 173 kB |
| Wirebuf main C++17, Clang | 1.3 s | 192 MB | 8.8 G | 42 kB |

GCC computes the hashes while it compiles, so the code only returns constants.
Clang computes each hash once at run time, from tables that the code size does
not include.

`WITH_VERSION` makes saving these structs 1.0 G more expensive to compile in
C++17, and 1.2 G with reflection. On Cista++ `master` it is 11.7 G (GCC, `-O2`).

### Only including the header, `-O2`

| Build | CPU time | Peak memory |
|---|---:|---:|
| Cista++ master C++17 | 0.68 s | 182 MB |
| Cista++ master C++26 | 1.29 s | 297 MB |
| Wirebuf main C++17 | 0.74 s | 196 MB |
| Wirebuf main C++26, packs | 1.30 s | 307 MB |
| Wirebuf main C++26, engine | 1.52 s | 337 MB |

Most of the extra time in C++26 comes from the larger standard headers:
Cista++ `master` has it as well.

## 7. Method

| | |
|---|---|
| CPU | AMD Ryzen 7 7840HS, 16 threads, `performance` governor |
| System | Linux 7.0 |
| Compiler | GCC 16.2.0, `-DNDEBUG`; Clang 23.1.2 where noted |
| Run time | `tools/bench/runtime.cc`, the same file for all builds, pinned to one core |
| Repetitions | builds interleaved; 9 rounds of 2 runs at `-O2` and at `-O3`, each in random order, until no average changed by more than 1% over 3 rounds; best time counts; the Clang builds are part of the same rounds, and so is `4d94489` at `-O2` |
| Variation | the slowest round was 8% above the best in the median row, and up to 1.5× the best in 95% of the rows; the second-best round was 0.7% and up to 4.3% above it (without the constant-time loads) |

Limits:

- One machine. Clang was measured only in C++17, MSVC not at all.
- The machine was a desktop in use, not idle. Read differences in wall time below
  about 10% as equal, and use the instruction counts there.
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

## 8. How to reproduce

Run from a checkout of commit `d0a162d` of Wirebuf. Cista++ has no such benchmark, so its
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
