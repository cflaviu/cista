# Performance: `master` vs `reflection`

Run time, instruction counts and compile time of Cista with and without the work
on the `reflection` branch. Measured on 2026-12-31, with commit `29383e9`.

**Compared with** the `master` branch of [Cista++](https://github.com/felixguendling/cista):

| | |
|---|---|
| Commit | [`b42da7b39f1a1afdaf2beb584691ec2d4a45b951`](https://github.com/felixguendling/cista/commit/b42da7b39f1a1afdaf2beb584691ec2d4a45b951) |
| Commit time | 2026-12-30 20:52:22 UTC |

**Newer results** are in the
[implementation document, section 11](cpp26-implementation.md#11-performance). This report
does not include what its sections 10.4 and 10.5 say about saving directly to memory,
prediction, files, large blocks, hash tables and pointers. The benchmark has changed, too:
the time to save does not include a copy of the output any more, so do not compare its
numbers with the ones below. To reproduce the ones below, use the benchmark of commit
`29383e9`.

| Build | Source | Compiler flags |
|---|---|---|
| master C++17 | upstream `master` (`b42da7b`) | `-std=c++17` |
| reflection C++17 | `reflection` with `b42da7b` merged | `-std=c++17` |
| reflection C++26 | the same | `-std=c++26 -freflection` |

The compiler is GCC 16, except where a build is marked "Clang". All builds use
the default hash function, WYHASH.

**The baseline has changed.** Earlier versions of this report compared with
`4d94489`. Since then, `master` has adopted several optimizations of this branch
(PR #297). So the gains below are smaller than the ones reported before, although
`reflection` is faster than it was: they only show what the branch adds to a
`master` that already has these optimizations. Section 5 has the details and
compares with `4d94489`.

## 1. Summary

- **C++26 with reflection:** at `-O2`, saving is 1.5× and loading 1.8× as fast as
  on `master` (geometric means). Most of that comes from messages with a type
  hash. Without them it is 1.12× and 1.30×.
- **C++17:** 1.45× and 1.50×. Without the messages with a type hash it is 1.08×
  and 1.05×.
- **Messages with `WITH_VERSION` are 11× to 23× as fast**, in every build: the
  type hash is a constant and no longer computed for each message.
- **Where reflection helps most:** loading `forest` with `DEEP_CHECK` (3.6×),
  `forest` (1.7×), `raw-pointers` and `deep-nesting` (1.5×), `strings` and
  `wide-strings` (1.4×), and saving `forest` (1.4×).
- **Saving big-endian vectors of numbers** takes 32% less time at `-O2`, and 44%
  less if the compiler may use SSSE3. The tables of sections 2 and 4 show less,
  because they include a copy of the buffer: see "Big-endian numbers in detail"
  in section 2.
- **Some results are slower than on `master`:**
  - Saving an `rtree` to a file takes 0.45 to 0.47 ms instead of 0.39 ms.
    `reflection` clears deleted entries, so that they do not reach the file;
    `master` writes them. Saving to memory is 1.4× as fast.
  - Saving `indexed-pods` takes 8% to 14% longer in the builds without
    reflection.
  - Loading `recs` takes 5% to 7% longer without reflection at `-O2`, with no
    more instructions than on `master`. At `-O3` it does not.
  - Saving a small message without a type hash executes 30 to 40 instructions
    more in C++26, and takes 1 to 2 ns longer.
- **The output did not change:** every build writes byte-identical buffers for
  all 19 workloads.
- **Compiling wide structs** is 2.7× as fast with reflection and 2.6× as fast in
  C++17 (`-O2`).
- **A file that uses type hashes** compiles 2.3× as fast in C++17 and 1.2× as
  fast with reflection.

One cost remains: including the header takes about twice as long in C++26 as in
C++17. It does on `master`, too.

Geometric mean of the speedup in wall time over `master` C++17:

| Build | Save, `-O2` | Load, `-O2` | Save, `-O3` | Load, `-O3` |
|---|---:|---:|---:|---:|
| master C++26 | 1.03× | 1.06× | 1.08× | 1.04× |
| reflection C++17 | 1.45× | 1.50× | 1.42× | 1.44× |
| reflection C++26, packs | 1.43× | 1.50× | 1.43× | 1.46× |
| reflection C++26, engine | 1.49× | 1.82× | 1.49× | 1.79× |
| reflection C++17, Clang | 1.43× | 1.46× | 1.41× | 1.45× |

The same without `msg-version` and `msg-version-integrity`:

| Build | Save, `-O2` | Load, `-O2` | Save, `-O3` | Load, `-O3` |
|---|---:|---:|---:|---:|
| master C++26 | 0.99× | 1.02× | 1.03× | 0.99× |
| reflection C++17 | 1.08× | 1.05× | 1.06× | 1.01× |
| reflection C++26, packs | 1.07× | 1.04× | 1.09× | 1.02× |
| reflection C++26, engine | 1.12× | 1.30× | 1.14× | 1.29× |
| reflection C++17, Clang | 1.07× | 1.03× | 1.05× | 1.02× |

"Packs" is the C++26 build without `-freflection`. The Clang row compares with
`master` C++17 compiled by Clang. The load columns leave out `pods` and
`indexed-pods`, which every build loads in constant time. The save columns leave
out `rtree-file`, the only workload that saves to a file.

## 2. Wall time at `-O2`

Time for one operation on the whole data set; "gain" is `master` C++17 divided
by the build. Section 7 describes the workloads.

### Save

| Workload | master C++17 | reflection C++17 | reflection C++26 | C++17 gain | C++26 gain |
|---|---:|---:|---:|---:|---:|
| pods | 54.4 ms | 50.6 ms | 50.6 ms | 1.07× | 1.08× |
| pods-big-endian | 65.6 ms | 58.8 ms | 59.6 ms | 1.12× | 1.10× |
| recs | 33.8 ms | 32.4 ms | 32.5 ms | 1.04× | 1.04× |
| forest | 5.11 ms | 5.18 ms | 3.70 ms | 0.98× | 1.38× |
| forest-deep-check | 5.20 ms | 5.17 ms | 3.78 ms | 1.01× | 1.38× |
| msg | 22 ns | 21 ns | 24 ns | 1.05× | 0.94× |
| msg-version | 469 ns | 25 ns | 26 ns | 18.8× | 18.0× |
| msg-version-integrity | 483 ns | 41 ns | 43 ns | 11.9× | 11.3× |
| msg-static-version | 25 ns | 24 ns | 26 ns | 1.02× | 0.96× |
| strings | 2.09 ms | 1.82 ms | 1.72 ms | 1.15× | 1.22× |
| deep-nesting | 1.17 ms | 1.16 ms | 1.17 ms | 1.01× | 1.00× |
| raw-pointers | 5.44 ms | 5.30 ms | 5.31 ms | 1.03× | 1.03× |
| hash-map | 0.67 ms | 0.46 ms | 0.50 ms | 1.45× | 1.34× |
| hash-map-strings | 1.91 ms | 1.62 ms | 1.59 ms | 1.18× | 1.20× |
| indexed-pods | 5.98 ms | 6.51 ms | 5.70 ms | 0.92× | 1.05× |
| ints-big-endian | 7.87 ms | 7.51 ms | 7.36 ms | 1.05× | 1.07× |
| wide-strings | 1.33 ms | 1.37 ms | 1.32 ms | 0.98× | 1.01× |
| rtree | 6.64 ms | 4.90 ms | 4.89 ms | 1.35× | 1.36× |
| rtree-file | 0.39 ms | 0.45 ms | 0.47 ms | 0.87× | 0.85× |

### Load

| Workload | master C++17 | reflection C++17 | reflection C++26 | C++17 gain | C++26 gain |
|---|---:|---:|---:|---:|---:|
| pods | 281 ns | 280 ns | 270 ns | 1.00× | 1.04× |
| pods-big-endian | 3.10 ms | 3.03 ms | 3.06 ms | 1.02× | 1.01× |
| recs | 0.93 ms | 1.00 ms | 0.79 ms | 0.93× | 1.17× |
| forest | 0.86 ms | 0.82 ms | 0.50 ms | 1.06× | 1.74× |
| forest-deep-check | 1.82 ms | 1.72 ms | 0.51 ms | 1.05× | 3.6× |
| msg | 22 ns | 21 ns | 21 ns | 1.05× | 1.05× |
| msg-version | 486 ns | 21 ns | 21 ns | 22.9× | 23.2× |
| msg-version-integrity | 472 ns | 31 ns | 31 ns | 15.1× | 15.3× |
| msg-static-version | 22 ns | 21 ns | 22 ns | 1.04× | 1.01× |
| strings | 0.50 ms | 0.47 ms | 0.35 ms | 1.06× | 1.42× |
| deep-nesting | 0.26 ms | 0.23 ms | 0.18 ms | 1.14× | 1.46× |
| raw-pointers | 0.73 ms | 0.61 ms | 0.48 ms | 1.19× | 1.51× |
| hash-map | 0.16 ms | 0.15 ms | 0.15 ms | 1.05× | 1.04× |
| hash-map-strings | 0.48 ms | 0.48 ms | 0.49 ms | 1.00× | 0.98× |
| indexed-pods | 160 ns | 50 ns | 120 ns | 3.2× | 1.33× |
| ints-big-endian | 1.38 ms | 1.36 ms | 1.32 ms | 1.01× | 1.05× |
| wide-strings | 0.23 ms | 0.23 ms | 0.16 ms | 1.01× | 1.44× |
| rtree | 0.13 ms | 0.12 ms | 0.13 ms | 1.09× | 1.06× |

- The `msg` rows measure one small message. Each load is timed on its own, so
  about 20 ns of the time is the clock, and the real gain is larger than shown.
- `pods` and `indexed-pods` load in constant time. Their load times are single
  events of about 100 ns and vary by more than a factor of 2: only the
  instruction counts can be compared.
- Each save also copies the finished buffer once, in every build. This hides
  part of the gain, mostly for large vectors such as `pods` and `recs`.
- `rtree` nodes are saved in blocks of 1 MiB, from copies in which deleted
  entries are cleared.

### Big-endian numbers in detail

`ints-big-endian` gains only 5% to 7% when saving, although it executes 36% fewer
instructions (section 3). The copy of the finished buffer, 20 MB in this
workload, hides most of the difference. This is the same vector of 5,000,000
integers, saved into a buffer with reserved memory and without that copy:

| Compiler flags | Build | Instructions per integer | Time | Gain |
|---|---|---:|---:|---:|
| `-O2` | master C++17 | 14.4 | 4.16 ms | |
| | reflection C++17 | 9.2 | 2.84 ms | 1.46× |
| | reflection C++26 | 9.2 | 2.82 ms | 1.48× |
| `-O2 -mssse3` | master C++17 | 14.4 | 4.19 ms | |
| | reflection C++17 | 3.2 | 2.35 ms | 1.78× |
| | reflection C++26 | 3.2 | 2.32 ms | 1.81× |
| `-O3 -march=native` | master C++17 | 15.4 | 4.30 ms | |
| | reflection C++17 | 0.9 | 2.26 ms | 1.90× |
| | reflection C++26 | 0.9 | 2.27 ms | 1.89× |

- `master` writes each converted number on its own, and checks the bounds of the
  buffer every time. `reflection` converts 64 numbers in a local array and writes
  them with one check.
- The loop over these 64 numbers has no other exit, so the compiler can convert
  several numbers at once if SSSE3 or newer is allowed. The flags do not help
  `master`.
- This applies to vectors of numbers and to wide strings. Structs are converted
  member by member in every build: `pods-big-endian` executes 1% more
  instructions than on `master`.
- Loading is the same in all builds (section 3).

Best of 8 rounds of 20 saves each, in random order. The slowest round was at most
6% above the best, except for one of 11%. Section 8 has the program.

## 3. Instructions at `-O2`

Instructions executed in user space. They hardly vary between runs, so they
show small differences better than wall time does.

### Save

| Workload | master C++17 | reflection C++17 | reflection C++26 | C++17 gain | C++26 gain |
|---|---:|---:|---:|---:|---:|
| pods | 14.5 M | 14.5 M | 14.5 M | 1.00× | 1.00× |
| pods-big-endian | 180.5 M | 182.5 M | 182.5 M | 0.99× | 0.99× |
| recs | 67.2 M | 64.2 M | 57.9 M | 1.05× | 1.16× |
| forest | 73.9 M | 74.4 M | 55.1 M | 0.99× | 1.34× |
| forest-deep-check | 73.9 M | 74.4 M | 55.1 M | 0.99× | 1.34× |
| msg | 453 | 450 | 487 | 1.01× | 0.93× |
| msg-version | 7,553 | 504 | 546 | 15.0× | 13.8× |
| msg-version-integrity | 7,809 | 760 | 814 | 10.3× | 9.6× |
| msg-static-version | 508 | 504 | 546 | 1.01× | 0.93× |
| strings | 22.7 M | 22.9 M | 23.7 M | 0.99× | 0.96× |
| deep-nesting | 18.6 M | 17.4 M | 17.2 M | 1.06× | 1.08× |
| raw-pointers | 67.9 M | 69.1 M | 64.2 M | 0.98× | 1.06× |
| hash-map | 615,389 | 615,394 | 615,418 | 1.00× | 1.00× |
| hash-map-strings | 13.5 M | 14.4 M | 12.7 M | 0.94× | 1.06× |
| indexed-pods | 10.5 M | 11.0 M | 3.6 M | 0.95× | 2.9× |
| ints-big-endian | 73.6 M | 47.3 M | 47.3 M | 1.56× | 1.56× |
| wide-strings | 12.3 M | 12.8 M | 12.5 M | 0.96× | 0.98× |
| rtree | 2.6 M | 3.5 M | 3.5 M | 0.74× | 0.74× |
| rtree-file | 6,766 | 220,941 | 220,852 | 0.03× | 0.03× |

### Load

| Workload | master C++17 | reflection C++17 | reflection C++26 | C++17 gain | C++26 gain |
|---|---:|---:|---:|---:|---:|
| pods | 358 | 316 | 351 | 1.13× | 1.02× |
| pods-big-endian | 54.0 M | 54.0 M | 54.0 M | 1.00× | 1.00× |
| recs | 25.2 M | 25.1 M | 19.5 M | 1.01× | 1.29× |
| forest | 20.5 M | 20.5 M | 13.5 M | 1.00× | 1.52× |
| forest-deep-check | 42.0 M | 42.0 M | 13.5 M | 1.00× | 3.1× |
| msg | 351 | 351 | 350 | 1.00× | 1.00× |
| msg-version | 7,404 | 361 | 356 | 20.5× | 20.8× |
| msg-version-integrity | 7,595 | 551 | 555 | 13.8× | 13.7× |
| msg-static-version | 361 | 361 | 356 | 1.00× | 1.01× |
| strings | 12.8 M | 12.8 M | 9.2 M | 1.00× | 1.39× |
| deep-nesting | 7.1 M | 6.7 M | 5.4 M | 1.06× | 1.32× |
| raw-pointers | 19.0 M | 17.4 M | 14.0 M | 1.09× | 1.36× |
| hash-map | 3.8 M | 3.8 M | 3.8 M | 1.00× | 1.00× |
| hash-map-strings | 7.5 M | 7.5 M | 7.5 M | 1.00× | 1.00× |
| indexed-pods | 358 | 316 | 351 | 1.13× | 1.02× |
| ints-big-endian | 30.0 M | 30.0 M | 30.0 M | 1.00× | 1.00× |
| wide-strings | 5.9 M | 5.7 M | 4.5 M | 1.04× | 1.31× |
| rtree | 320,255 | 618,721 | 618,719 | 0.52× | 0.52× |

- Loading an `rtree` executes more instructions, because `reflection` also
  checks that the tree is consistent. The time is about the same.
- In `rtree-file`, `master` writes all nodes with one call, so the program itself
  has next to nothing to do.

## 4. Wall time at `-O3`

### Save

| Workload | master C++17 | reflection C++17 | reflection C++26 | C++17 gain | C++26 gain |
|---|---:|---:|---:|---:|---:|
| pods | 51.3 ms | 50.5 ms | 50.4 ms | 1.02× | 1.02× |
| pods-big-endian | 60.1 ms | 59.3 ms | 59.0 ms | 1.01× | 1.02× |
| recs | 31.9 ms | 32.3 ms | 32.0 ms | 0.99× | 1.00× |
| forest | 5.91 ms | 5.85 ms | 3.61 ms | 1.01× | 1.64× |
| forest-deep-check | 5.76 ms | 5.95 ms | 3.56 ms | 0.97× | 1.62× |
| msg | 22 ns | 21 ns | 24 ns | 1.05× | 0.95× |
| msg-version | 418 ns | 24 ns | 25 ns | 17.2× | 16.8× |
| msg-version-integrity | 411 ns | 37 ns | 39 ns | 11.1× | 10.5× |
| msg-static-version | 25 ns | 23 ns | 26 ns | 1.10× | 0.98× |
| strings | 2.05 ms | 1.73 ms | 1.78 ms | 1.19× | 1.15× |
| deep-nesting | 1.07 ms | 1.02 ms | 1.04 ms | 1.05× | 1.03× |
| raw-pointers | 5.48 ms | 5.52 ms | 4.99 ms | 0.99× | 1.10× |
| hash-map | 0.60 ms | 0.46 ms | 0.50 ms | 1.32× | 1.20× |
| hash-map-strings | 1.81 ms | 1.61 ms | 1.39 ms | 1.12× | 1.30× |
| indexed-pods | 5.90 ms | 6.53 ms | 5.71 ms | 0.90× | 1.03× |
| ints-big-endian | 7.70 ms | 7.30 ms | 7.29 ms | 1.06× | 1.06× |
| wide-strings | 1.37 ms | 1.34 ms | 1.35 ms | 1.02× | 1.02× |
| rtree | 6.56 ms | 4.95 ms | 4.98 ms | 1.33× | 1.32× |
| rtree-file | 0.39 ms | 0.45 ms | 0.46 ms | 0.88× | 0.85× |

### Load

| Workload | master C++17 | reflection C++17 | reflection C++26 | C++17 gain | C++26 gain |
|---|---:|---:|---:|---:|---:|
| pods | 270 ns | 271 ns | 271 ns | 1.00× | 1.00× |
| pods-big-endian | 3.03 ms | 3.06 ms | 3.02 ms | 0.99× | 1.00× |
| recs | 0.88 ms | 0.86 ms | 0.79 ms | 1.02× | 1.12× |
| forest | 0.82 ms | 0.82 ms | 0.45 ms | 0.99× | 1.81× |
| forest-deep-check | 1.73 ms | 1.80 ms | 0.46 ms | 0.96× | 3.8× |
| msg | 21 ns | 21 ns | 20 ns | 1.01× | 1.07× |
| msg-version | 422 ns | 21 ns | 20 ns | 19.7× | 21.4× |
| msg-version-integrity | 428 ns | 28 ns | 27 ns | 15.3× | 15.6× |
| msg-static-version | 21 ns | 21 ns | 20 ns | 0.99× | 1.05× |
| strings | 0.49 ms | 0.50 ms | 0.35 ms | 0.97× | 1.41× |
| deep-nesting | 0.22 ms | 0.21 ms | 0.17 ms | 1.05× | 1.27× |
| raw-pointers | 0.56 ms | 0.55 ms | 0.42 ms | 1.02× | 1.34× |
| hash-map | 0.15 ms | 0.15 ms | 0.15 ms | 1.00× | 0.99× |
| hash-map-strings | 0.47 ms | 0.48 ms | 0.47 ms | 0.98× | 1.00× |
| indexed-pods | 130 ns | 81 ns | 51 ns | 1.60× | 2.5× |
| ints-big-endian | 1.32 ms | 1.31 ms | 1.31 ms | 1.01× | 1.01× |
| wide-strings | 0.22 ms | 0.22 ms | 0.16 ms | 1.01× | 1.38× |
| rtree | 0.15 ms | 0.13 ms | 0.12 ms | 1.12× | 1.20× |

## 5. Compared with the version before this work

[`4d94489`](https://github.com/felixguendling/cista/commit/4d944895df53532dda89415d2ffbf3880001dad9) (2026-12-23 19:54:29 UTC)
is the version of `master` that this work started from. Geometric mean of the
speedup in wall time over it, at `-O2`, with the same workloads left out as in
section 1:

| Build | Save | Load |
|---|---:|---:|
| master (`b42da7b`) C++17 | 1.78× | 7.5× |
| reflection C++17, before the merge (`6954641`) | 1.70× | 3.8× |
| reflection C++26, engine, before the merge (`6954641`) | 2.48× | 7.3× |
| reflection C++17 | 2.57× | 11.2× |
| reflection C++26, engine | 2.65× | 13.5× |

Saving an `rtree` to a file took 193 ms with `4d94489`, and takes 0.45 to 0.47 ms now.

The two rows "before the merge" are from the report of 2026-12-27; the others were
measured for this one.

These optimizations were on this branch by 2026-12-27, and are in `master` since
2026-12-30, in its own implementation. Some of them were limited to the reflection
engine here, and `master` has them for every compiler:

- no second write or check for each element of a block that has been copied
- functions that throw are kept out of line
- objects are only recorded for pointers if there are pointers to resolve
- the members of a struct are visited without building tuples
- `rtree` nodes are saved to a file with few writes

In the other direction, this branch has taken over from `master` the forced inlining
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
| master C++17 | 14.9 s | 668 MB | 115.1 G | 359 kB |
| master C++26 | 16.7 s | 780 MB | 123.8 G | 395 kB |
| reflection C++17 | 5.6 s | 540 MB | 37.4 G | 102 kB |
| reflection C++26, packs | 5.9 s | 508 MB | 36.2 G | 102 kB |
| reflection C++26, engine | 5.5 s | 394 MB | 36.6 G | 88 kB |
| master C++17, Clang | 6.9 s | 382 MB | 48.5 G | 317 kB |
| reflection C++17, Clang | 4.3 s | 303 MB | 28.6 G | 120 kB |

### Saving and loading, `-O0`

| Build | CPU time | Peak memory | Compiler instructions | Code size |
|---|---:|---:|---:|---:|
| master C++17 | 11.8 s | 1,260 MB | 89.1 G | 3,242 kB |
| master C++26 | 13.3 s | 1,314 MB | 94.9 G | 3,304 kB |
| reflection C++17 | 8.3 s | 1,021 MB | 60.3 G | 1,944 kB |
| reflection C++26, packs | 7.1 s | 866 MB | 49.5 G | 1,701 kB |
| reflection C++26, engine | 3.9 s | 393 MB | 25.1 G | 220 kB |
| master C++17, Clang | 5.1 s | 835 MB | 39.9 G | 3,579 kB |
| reflection C++17, Clang | 4.3 s | 724 MB | 33.3 G | 2,158 kB |

In structs with more than 16 members, the code for a member is not forced into
the function for the struct. This is what keeps these times low.

### Type hashes only, `-O2`

| Build | CPU time | Peak memory | Compiler instructions | Code size |
|---|---:|---:|---:|---:|
| master C++17 | 3.1 s | 340 MB | 24.8 G | 64 kB |
| master C++26 | 4.1 s | 398 MB | 30.0 G | 64 kB |
| reflection C++17 | 1.4 s | 265 MB | 9.2 G | 11 kB |
| reflection C++26, packs | 1.8 s | 347 MB | 10.6 G | 11 kB |
| reflection C++26, engine | 2.5 s | 359 MB | 15.5 G | 11 kB |
| master C++17, Clang | 2.8 s | 287 MB | 20.0 G | 173 kB |
| reflection C++17, Clang | 1.4 s | 190 MB | 8.7 G | 42 kB |

GCC computes the hashes while it compiles, so the code only returns constants.
Clang computes each hash once at run time, from tables that the code size does
not include.

`WITH_VERSION` makes saving these structs 1.1 G more expensive to compile in
C++17, and 1.4 G with reflection. On `master` it is 11.8 G (GCC, `-O2`).

### Only including the header, `-O2`

| Build | CPU time | Peak memory |
|---|---:|---:|
| master C++17 | 0.73 s | 182 MB |
| master C++26 | 1.44 s | 298 MB |
| reflection C++17 | 0.78 s | 190 MB |
| reflection C++26, packs | 1.41 s | 301 MB |
| reflection C++26, engine | 1.59 s | 324 MB |

Most of the extra time in C++26 comes from the larger standard headers:
`master` has it as well.

## 7. Method

| | |
|---|---|
| CPU | AMD Ryzen 7 7840HS, 16 threads, `performance` governor |
| System | Linux 7.0 |
| Compiler | GCC 16.2.0, `-DNDEBUG`; Clang 23.1.2 where noted |
| Run time | `tools/bench/runtime.cc`, the same file for all builds, pinned to one core |
| Repetitions | builds interleaved; 14 rounds of 2 runs at `-O2` and at `-O3`, each in random order; best time counts; the Clang builds and `4d94489` are part of the same rounds |
| Variation | the slowest round was 31% above the best in the median row, and up to 2.8× the best in 95% of the rows; the second-best round was 3% and up to 7% above it (without the constant-time loads) |

Limits:

- One machine. Clang was measured only in C++17, MSVC not at all.
- The machine was a desktop in use, not idle. Read differences in wall time below
  about 10% as equal, and use the instruction counts there.
- Compile times are single runs, with five compilers running in parallel. Only
  including the header was measured five times, one at a time (median). The
  instruction counts of the compiler do not depend on that.
- `master` saves what deleted `rtree` entries have left behind. The workloads
  clear it before saving, so that all builds write the same bytes.

Workloads:

| Workload | Data |
|---|---|
| pods | vector of 2,000,000 plain structs of 40 bytes |
| pods-big-endian | the same, saved as big endian |
| recs | 300,000 structs with a string, a vector and nested structs |
| forest | 500,000 `unique_ptr`s to small structs |
| forest-deep-check | the same with `DEEP_CHECK` |
| msg | one small message with a string |
| msg-version, -integrity, -static-version | the same with a type hash, a checksum or a static type hash |
| strings | 300,000 strings, a third of them short |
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

Run from a checkout of `reflection`. `master` has no
benchmark, so its headers are compiled with the benchmark of this branch.

```sh
tmp=$(mktemp -d)
git archive b42da7b include | tar x -C "$tmp"
b=tools/bench/runtime.cc

g++-16 -std=c++17 -O2 -DNDEBUG -I"$tmp/include" $b -o "$tmp/master17"
g++-16 -std=c++17 -O2 -DNDEBUG -Iinclude $b -o "$tmp/reflection17"
g++-16 -std=c++26 -freflection -O2 -DNDEBUG -Iinclude $b -o "$tmp/reflection26"

for x in master17 reflection17 reflection26; do
  taskset -c 6 "$tmp/$x" --runs 3 > "$tmp/$x.txt"
done
python3 tools/bench/compare.py --baseline "$tmp/master17.txt" \
  "$tmp/reflection17.txt" "$tmp/reflection26.txt"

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
