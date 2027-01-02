# Where Wirebuf can still get faster: findings and plan

**Status:** reviewed for regressions, phases 0 to 4 are done ·
**Measured:** 2027-01-01 at commit `b02ef25`,
GCC 16.2, `-O2`, C++26 with reflection, AMD Ryzen 7 7840HS · **Builds on:**
[performance report](cpp26-performance-report.md),
[implementation document](cpp26-implementation.md)

## 1. Summary

"Today" is commit `b02ef25` in this document, before phase 1.

Saving and loading the workloads of `tools/bench/runtime.cc` is close to what the memory
allows. The large gains that are left are in code that **no benchmark covered** before phase 0:

| Finding | Benchmark | Today | Possible | Gain | Evidence |
|---|---|---:|---:|---:|---|
| Loading a pointer graph with `DEEP_CHECK` | `raw-pointers-deep-check` | 41 ms | 2.9 ms | 14× | prototype |
| Copying a hash map with plain entries | `hash-map copy` | 7.6 ms | 0.14 ms | 56× | prototype |
| `bitset::for_each_set_bit` | `bitset for-each-set-bit` | 30 ns/word | 1.7 ns/word | 18× | prototype |
| Comparing two equal short strings | `string-short equal` | 5.7 ns | 0.84 ns | 6.7× | prototype |
| Saving pointers into many indexed vectors | `indexed-vectors` | 35 ms | 11 ms | 3.1× | prototype |
| Saving nested, scattered strings | `nested-strings` | 5.6 ms | 1.9 ms | 3.0× | prototype |
| `ZERO_PADDING` for plain structs | `padded-zero-padding` | 3.2 ms | 1.3 ms | 2.5× | prototype |
| Finding long string keys in a hash map | `hash-map-strings find-long` | 53 ns | 25 ns | 2.2× | prototype |
| `rtree` search | `rtree search` | 765 ns | 407 ns | 1.9× | prototype |
| Saving to a `cista::file` | `recs-file` has a smaller file | 5.9 ms | 3.3 ms | 1.8× | measured with a buffer and `pwrite()` |
| Filling a hash map of known size | `hash-map insert`, `insert-sized` | 20 ns/entry | 12 ns/entry | 1.7× | measured with `resize()` |
| Including `serialization.h` | `wide_structs.py --op headers` | 1.43 s | about 0.9 s | 1.6× | estimate from the standard headers |

"Prototype" means a quick change in a copy of the headers. With all prototypes together, the
600 test cases that existed then pass (C++26, GCC 16), and the 24 older workloads write the
same bytes.

**The review found four mistakes in these prototypes that no test had noticed.** Section 4 has
them, and the tests and benchmarks that now find them. The numbers for `DEEP_CHECK` and for copying hash maps
are from corrected prototypes, which pass all new tests in C++17 and C++26. Not run on the
prototypes yet: the complete C++17 tests and the fuzz targets.

The recommended order is section 5. The decisions are in section 6. The numbers in section 3 are
from the first measurements, before the benchmarks existed, so they differ a little from this table.

## 2. What is already at its limit

No work is planned here.

| Operation | Why |
|---|---|
| Copying large blocks (`pods`) | 18 GB/s. A hand-written AVX2 loop is at most 7% faster, and non-temporal stores are 1.7× slower or worse on this CPU |
| Saving `recs` and `forest` | 1.3× the time of a plain copy of the same number of bytes |
| Loading one `msg` | 1.5 ns without the clock, 37 instructions |
| Checksum (`WITH_INTEGRITY`) | 32 GB/s on 80 MB, limited by reading the memory |
| Loading from a file | `mmap` with `READ` takes 0.28 ms for 12.8 MB, 2.3× as fast as `content()`. Loading all pages ahead (`MADV_POPULATE_READ`) makes it slower |

Already tried and dropped on `faster-load-save`, not repeated here: threads, `MAP_POPULATE`,
`MADV_POPULATE_WRITE`, and prefetching for hash tables.

## 3. Findings

### 3.1 `DEEP_CHECK` remembers visited objects in a `std::set`

`deep_check_context::checked_` allocates a tree node for every pointer target. A graph of
100,000 nodes with 200,000 pointers takes 61 ms to load, 180 times as long as without
`DEEP_CHECK` (0.34 ms).

| Version | Time | Instructions per node |
|---|---:|---:|
| `std::set` (today) | 61 ms | 3,105 |
| hash table | 12 ms | 854 |
| bitmap | 2.8 ms | 646 |

**Use the set for the first targets, then a bitmap:** one bit for each aligned position in the
buffer, for each type. It needs 1/64 of the buffer size for each type with an alignment of 8, and
1/8 for an alignment of 1. So it must not be created for a few pointers: for one pointer in a
buffer of 32 MB, clearing the bitmap took 9 µs, and the whole load takes 0.5 µs today. The
corrected prototype creates it when there is one target for every 128 words of the bitmap. It
loads the graph in 2.9 ms, and the large buffer with one pointer in the same time as today.

With `UNCHECKED`, a target can be outside of the buffer, so the set has to stay there. A hash
table is slower than a bitmap, and a crafted buffer could choose addresses that collide.

### 3.2 Strings are compared byte by byte

- `cista::equal_to` treats strings like any other range and compares one character per
  step. Every lookup in a hash map with string keys does this. `memcmp` halves the time.
- `size()` of a short string calls `memchr()`, and `==` calls it twice. Eight bytes at a
  time need no call. Sorting short strings takes 78 instead of 126 ns per element.
- **Trap:** with the faster `size()`, saving `msg` took 132 instead of 111 instructions,
  because `serialize()` calls `size()` although it knows that the string is long. If it reads
  `h_.size_` directly, it is back at 111. Saving `hash-map-strings` still takes 1.3% more.
- **Limits:** the bytes behind the end of a short string are not always equal, so 16 equal bytes
  prove that two strings are equal, but different ones prove nothing. `memcmp` must not get a
  null pointer, not even for 0 bytes. `size()` with eight bytes at a time is for little endian
  only, and must use the functions of `bit_counting.h`, because MSVC has no `__builtin_ctzll`.

### 3.3 Hash tables

- **Copying** inserts every entry again. Copying the slots and control bytes takes 0.7
  instead of 37 ns per entry, and 33 instead of 94 ns with strings. Entries that are not
  trivially copyable, such as strings and offset pointers, have to be copied as objects. This is
  only possible if the table has no deleted slots **and** is as small as a new one. If not, the
  copy of a map that once had 100,000 entries and has 10 left would be saved with 2,228,264
  bytes instead of 312.
- **There is no `reserve()`.** Growing step by step takes 20 ns per entry, and 12 ns if the
  table has its final size. If the system has to provide the memory first, it is 41 and 20 ns.
  (An earlier version of this plan said 46 and 13 ns. It compared new memory with used memory.)
- **Deleted slots are never cleaned up.** After 1,000,000 inserts and deletes with 1,000
  live entries, the table has 4,095 slots, and all of them are saved. Abseil rehashes at the
  same capacity if at most 25/32 of the slots are in use. That rule halved the table in the
  prototype, but inserting and deleting became 22% slower, because every rehash gets new
  memory. It is only worth it in place.

The first and the third point change which bytes are saved (decision 1).

### 3.4 Prefetching stops at the first level

`prefetch_after` loads the blocks that the elements of a vector own, 16 elements ahead. It
does not look into these blocks, and it does nothing for vectors of 16 elements or fewer. So
a `vector` of structs with a few strings each waits for every string. Loading the second
level, too, takes 1.6 instead of 5.1 ms, and 3.7 instead of 6.0 ms if the inner vectors are
scattered as well.

**Cost:** saving `deep-nesting`, where everything is in order, took 9% more instructions
and 5% more time. The sampling that protects the first level has to cover the second.

### 3.5 `ZERO_PADDING` writes each gap on its own

For structs whose only work is clearing padding, reflection knows the bytes to keep at
compile time. One mask per 8 bytes takes 12 instead of 66 instructions per struct. The same
idea fits into the byte permutation for `SERIALIZE_BIG_ENDIAN`, which can also write zeros.
The mask needs reflection. Section 3.11 has a smaller change for C++17.

### 3.6 Pointers into indexed vectors use a `std::map`

With 30,000 indexed vectors and 300,000 pointers into them, saving takes 35 ms, most of it in
cache misses of the `std::map`. The rule that an earlier object wins has to stay.

**The pointers cannot be resolved at the end.** If an element is saved a second time later, they
would then point to the second copy. So a pointer needs its answer at once, also while vectors are
still being added. Sorting one array again for every vector would take quadratic time.

**What works in the prototype:** vectors that arrive in ascending order of their memory are
appended to a sorted array. All others go to a sorted list of up to 32 entries, which becomes a
sorted array of its own when it is full. Arrays are merged when the next one has over 1/8 of
their size, and when `n / 8` searches have been made. The search has no branch that depends on
the data.

| Workload | Today | Prototype | Instructions |
|---|---:|---:|---:|
| `indexed-vectors` | 33 to 37 ms | 11 ms | 18 to 22% more |
| `indexed-vectors-in-turns` | 14 to 16 ms | 8.5 to 10 ms | 22 to 47% more |

It is faster because it waits less for the memory, not because it does less, so the limits in
`exceptions.txt` have to rise. Measure with the complete benchmark: run alone, the vectors are in
ascending order and look better than they are. The table must only be created for the first
indexed vector, or saving `msg` in C++17 takes 1% more instructions.

### 3.7 Files

Saving 12.8 MB to ext4, in the page cache:

| Way | Time |
|---|---:|
| new buffer, then `pwrite()` in parts of 1 MB | 3.3 ms |
| `cista::file` | 5.9 ms |
| `buf<mmap>` with reserved size, no `msync()` | 8.4 ms |
| `buf<mmap>`, no `msync()` | 11.3 ms |
| `buf<mmap>`, with its destructor | 27.9 ms |

- **`cista::file`** does not use direct saving, and writes blocks of 64 kB. If the size
  pass finds that the data are below a limit, they can be saved to memory and written at
  once. Above it, the cache stays, so memory use has a bound.
- **`buf<mmap>`** unmaps, grows and maps the file at every doubling. The size pass can
  replace this by one step. It will still be slower than `cista::file`, because every page
  of a shared mapping has its own page fault.
- **The destructor of `mmap`** waits for the disk (`MS_SYNC`), which takes most of the time
  (decision 2). See section 3.11.

### 3.8 Smaller findings

| Finding | Today | Possible | Evidence |
|---|---:|---:|---|
| `popcount` calls libgcc without `-mpopcnt` | 2.3 ns/word | 1.0 ns/word | prototype |
| `vector::erase(pos)` swaps element by element | 0.25 ns/element | 0.07 ns/element | `std::vector` |
| `equal_to` for vectors of plain structs | 0.66 ns/element | 0.33 ns/element | `memcmp` |
| `vector<bool>` is checked byte by byte when loading | 0.83 ms for 4 MB | not measured | – |
| Growing a large `vector<uint64_t>` without huge pages | 14 ms | 5.5 ms | prototype, no gain if the heap has the memory already |
| `offset_ptr` checks for null when it is dereferenced | 0.55 ns/element | 0.42 ns/element | prototype |

`erase(pos)` can only move bytes for types without offset pointers.

The last one is **not recommended**: `&v[0]` of an empty vector is null today and would
become an invalid address.

### 3.9 `rtree`

A rectangle with two `float` dimensions has 16 bytes, so one SSE comparison tests it
completely. This halves the search time and does not change the format. The comparison has to be
"greater", negated: with "less or equal", a rectangle with NaN gives another result than today.
`contains()` and `choose_least_enlargement()` have the same form, so inserting (136 ns per entry)
should gain, too; this is not measured. A function that builds the tree from a complete list
would avoid most of that work.

### 3.10 Compile time of the header

`serialization.h` takes 1.43 s to parse in C++26, and the standard headers alone 1.01 s.
Without `<complex>`, `<ostream>` and `<functional>`, and with `<bits/chrono.h>` in place of
`<chrono>`, they take 0.49 s. It only pays as a whole: with either `<chrono>` or `<complex>`
left in, it is still 0.88 s.

### 3.11 Where today's code is behind Cista++ `master`

The benchmarks found five operations that execute more instructions than `master`, or take
longer. Each of them was examined, and a fix was tried in a copy of the headers:

| Operation | `master` | Today | With the fix | Instructions: `master`, today, fix |
|---|---:|---:|---:|---:|
| `padded-zero-padding save`, C++17, `-O2` | 7.4 ms | 4.3 ms | 2.5 ms | 51 M, 86 M, **32 M** |
| `padded-zero-padding save`, C++26, `-O2` | 7.4 ms | 3.2 ms | 1.3 ms | 51 M, 66 M, **12 M** |
| `recs-mmap save`, C++26, `-O3` | 12 ms | 10 to 13 ms | 4.5 ms | 3.4 M, 3.8 M, 3.8 M |
| `indexed-vectors save`, C++17, `-O3` | 33 ms | 37 ms | 11 ms | 89 M, 95 M, 112 M |
| `recs load`, C++17, `-O3` | 0.84 ms | 1.11 ms | **0.80 ms** | 23.6 M, 22.2 M, 22.5 M |
| `rtree-file save`, `-O3` | 0.42 ms | 0.48 ms | 0.43 ms | 0.01 M, 0.22 M, 0.22 M |

- **`ZERO_PADDING`:** every gap is written by a function that is not inlined and checks the
  bounds for each of its writes. In C++17, it is enough to inline it and to check once per gap.
  Without the forced inlining, the same change was slower (5.9 ms). In C++26, the mask of section
  3.5 replaces it. A context of the user may have no member `t_`: the first version did not
  compile for one of the tests.
- **`recs-mmap`:** most of the time is the `msync()` of the destructor. Without it, saving takes
  4.5 ms. Saving directly into the mapping, in C++26, took 2.2 ms when this workload ran alone. In
  the complete benchmark, it also took 2.2 ms, but there the C++17 build without it took only
  1.9 ms. It executes more instructions, too (4.7 M). So it has to prove its gain first. The 11%
  more instructions than `master` are far below 1 ms and stay.
- **Indexed vectors:** see section 3.6.
- **`recs load` in C++17:** at `-O2`, the time is about the same as with `master` (from 9% less to
  5% more). At `-O3`, it is 30 to 40% longer, although there are fewer instructions and no more
  wrong branch predictions. The code is almost the same, but two passes of GCC arrange it in a way
  that waits longer for the memory. Prefetching 512 bytes ahead, for elements of 64 to 256 bytes,
  removes this in all four variants of the code layout that were tried. It is not for C++26, where
  loading `recs` takes 0.65 ms and works differently.
- **`rtree-file`:** the copies without deleted entries go to a buffer that is filled with zeros
  first, which is not necessary. What is left of the difference is below the noise. Smaller blocks
  were slower. The cleaning itself stays: deleted entries must not reach a file.

With these changes together (without the mask, which was tested earlier), the test suites pass in
C++17 (551 cases) and C++26 (630), eight test files that they affect pass with sanitizers, and
all workloads write the same bytes. Without reflection, the checks of single members when
loading cannot be left out: nobody knows if a function of the user visits them.

## 4. What could get worse

Each planned change was checked for what it could break or slow down. Where the tests did not
cover it, there is a new one, which passes with today's code. To check the tests themselves, they
ran with 31 variants of the headers that have one typical mistake each. All 31 were found.

| Change | What could go wrong | Found by |
|---|---|---|
| `DEEP_CHECK` with a bitmap | **Prototype:** crash with `UNCHECKED` | `deep_check_test.cc` |
| | **Prototype:** 15 times slower or worse for a large buffer with few pointers | `one-pointer-deep-check` |
| | Two targets share one bit: next to each other, or two types at one address | `deep_check_test.cc` |
| Comparing strings | Bytes behind the end, strings without memory, other character types | `equality_test.cc` |
| | **Prototype:** `memcmp` with a null pointer | `equality_test.cc` with sanitizers |
| `equal_to` with `memcmp` | Padding, NaN, -0.0, offset pointers, an enum with its own operator | `equality_test.cc` |
| `for_each_set_bit`, `popcount` | Bits behind the end after `~` or `one_out()`, another order | `bitset_test.cc`, `bitvec_test.cc`, `bit_counting_test.cc` |
| `vector::erase` | Offset pointers moved as bytes, last element | `vector_test.cc` |
| Second level of prefetching | Reading memory that is not owned | `save_target_test.cc` with sanitizers |
| | More instructions for data in order | `deep-nesting`, `nested-strings` |
| Mask for `ZERO_PADDING` | Last element, last bytes, big endian | `zero_padding_test.cc` |
| Writing zeros at once | Contexts without a buffer, bytes that two members share | `zero_padding_test.cc`, `cpp26_reflection_test.cc` |
| Indexed vectors | Another object for an element that is saved twice | `indexed_pointer_test.cc` |
| | Wrong vector if they are not in ascending order, overlap, or have the same elements | `indexed_pointer_test.cc` |
| | Slow if vectors and pointers take turns | `indexed-vectors-in-turns` |
| Prefetching when loading | Slower for other elements, above all in the `rtree` | `rtree load`, `recs-raw load` |
| `vector<bool>` in blocks | An invalid value is missed, above all in the last bytes | `untrusted_buffer_test.cc` |
| Files | Alignment behind existing content, full disk, read-only file | `file_test.cc` |
| `mmap` without `msync()` | Wrong size or content after the destructor | `mmap_test.cc` |
| Copying hash maps by slot | **Prototype:** the copy keeps a capacity that is much too large | `hash_table_copy_test.cc` |
| | Owned memory is shared, free slots are counted wrong | `hash_table_copy_test.cc` |
| Cleaning up deleted slots | `insert-erase` 22 to 48% slower, `find-hit` 7% more instructions (prototype) | `containers.cc` |
| SSE in the `rtree` | NaN, equal enlargements, other types and dimensions | `rtree_test.cc` |

**The CI does not protect today's speed.** It compares with Cista++ `master`, which is slower,
and allows 5% and 64 instructions more. 41 of 57 operations could take over 1.5 times as many
instructions as today, and 12 over 3 times as many, and the job would still pass. Therefore rule 2
below.

**Instructions are not the whole cost.** Clearing 500 kB for the bitmap is only about 700
instructions, but 9 µs. Look at the times, too, for everything that uses more memory.

## 5. Plan

Rules for every phase:

1. No saved byte and no hash changes, except for decision 1.
2. **Nothing gets slower than the version before.** Build `runtime.cc` and `containers.cc` against
   the headers before and after the change, in C++17 and C++26, and compare them with
   `compare.py --tolerance 0.01 --slack 2`. Use the same benchmark files for both: adding
   workloads changed `strings load` by 15%, because GCC inlined differently. Every line that
   still reports `SLOWER` needs a reason in the commit message, or the change is dropped.
3. The gates of the CI pass, at `-O2` and `-O3`. Count with `count_instructions.py` for them, as the
   CI does: callgrind counts more than the hardware for copies of large blocks.
4. Containers are built by every compiler, so their changes need C++17, Clang, MSVC and 32 bits.
   Changes in the engine are for GCC with reflection.
5. All tests pass in C++17, C++26 and with the single header, with valgrind, and with the address
   and undefined behavior sanitizers. Use `-fno-sanitize-recover=undefined`: without it, a finding
   is only printed, and the test passes. The CI uses it only for the type hashes today.
6. Changes in loading also need the fuzz targets and a run with `cista-test-mixed-backends`.
7. Every technique of the engine gets a `CISTA_NO_…` switch, like the existing ones.
8. One step is one commit, so that it can be reverted on its own.

### Phase 0: Benchmarks for what is not covered (done)

- `tools/bench/runtime.cc` has nine more workloads: `raw-pointers-deep-check`,
  `one-pointer-deep-check`, `nested-strings`, `nested-strings-shuffled`, `indexed-vectors`,
  `indexed-vectors-in-turns`, `recs-mmap`, `bools` and `padded-zero-padding`. The CI job runs
  them, too.
- `tools/bench/containers.cc` is new: hash maps, strings, vectors, bit sets and the `rtree`.
- The baselines are in `baseline-legacy-cxx17.txt`, `results-engine.txt` and
  `baseline-containers-cxx17.txt`.
- `compare.py` has the option `--slack`.
- The tests of section 4 are new: 4 files, and more cases in 10 others.

With the prototypes, these benchmarks show the gains of section 1. The "possible" numbers
themselves cannot be reproduced from the repository, because the prototypes are not in it.

**Found on the way:** four workloads execute more instructions than Cista++ `master`, and
have a limit in `exceptions.txt` until they are fixed.

| Workload | Instructions, against `master` | Time | Step |
|---|---:|---:|---|
| `padded-zero-padding` | +30% (`-O2`), +70% in C++17 | half | phase 2, steps 2 and 3: done, limit removed |
| `recs-mmap` | +11% (`-O3`) | same | phase 3, steps 2 and 3: done, 8× faster, limit raised |
| `indexed-vectors` | +6% (`-O3`, C++17) | same | phase 2, step 4: done, 4× faster, limit stays |
| `indexed-vectors-in-turns` | +9% (`-O3`, C++17) | same | phase 2, step 4: done, 2.5× faster, limit raised |

Section 3.11 has the causes, and two more operations: `recs load` and `rtree-file save`.

**New limits after phase 4:** in the first CI run with these workloads, seven operations executed
more instructions than allowed. Three limits came from hardware counters, and four operations had
none. None of the seven takes noticeably longer than before phase 1, so the limits were changed.
`exceptions.txt` has the reasons.

- **Raised:** `recs-file save` and `recs-mmap save` to 12 million, and
  `indexed-vectors-in-turns save` to 145 million. The last one needed 125 to 135 million, depending
  on the build and the heap.
- **New:** `bools save`, `nested-strings save`, `nested-strings-shuffled save` and
  `one-pointer-deep-check load`.

In C++17 at `-O3`, `bools save` takes 0.11 ms, but 0.10 ms with Cista++ `master`. That was the same
before phase 1.

### Phase 1: Large gains without side effects (done)

1. Set, then bitmap for `DEEP_CHECK` (3.1)
2. `equal_to` for strings, `size()` and `==` of short strings (3.2)
3. `for_each_set_bit`, `popcount`, `vector::erase`, `equal_to` for plain structs (3.8)

**Needs** phase 0. **Done when** the `DEEP_CHECK` graph loads in under 5 ms and
`one-pointer-deep-check` in the same time as today, lookups with long string keys take at most 60%
of today's time and with short ones at most 80%, and `msg` has not changed.

**Result**, at `-O2`. "Before" is commit `b02ef25`.

| Benchmark | Before | After | Instructions |
|---|---:|---:|---:|
| `raw-pointers-deep-check load`, C++26 | 42 ms | 3.3 ms | 25% |
| `hash-map-strings find-long` | 5.2 ms | 2.5 ms | 62% |
| `hash-map-strings find-short` | 2.4 ms | 1.8 ms | 80% |
| `string-short equal` | 5.8 ms | 0.86 ms | 21% |
| `string-short size` | 2.1 ms | 0.65 ms | 50% |
| `string-short sort` | 2.3 ms | 1.3 ms | 72% |
| `bitset for-each-set-bit` | 1.9 ms | 0.11 ms | 14% |
| `bitvec count` | 0.23 ms | 0.10 ms | 69% |
| `vector erase-first` | 0.50 ms | 0.15 ms | under 1% |
| `vector equal`, C++26 | 0.31 ms | 0.19 ms | 20% |

**Rule 2:** of all operations, two report `SLOWER`, both only at `-O2`, and both take the same
time as before: loading `one-pointer-deep-check` (38 to 56 instructions more) and saving
`hash-map-strings` in C++26 (1.3%, one instruction for each long string). `msg` has not changed.

**Different from the prototype:**

- Two allocations for the first object made `one-pointer-deep-check` slower. Now the first 32
  objects only go to the set, which needs one, as before.
- The state of the second pass made the first pass slower, also without `DEEP_CHECK`. Now the
  second pass is a function of its own.
- `popcount` uses bit tricks only with GCC for x86 without `-mpopcnt`. Clang and other processors
  already have a fast version.

**MSVC and 32 bits:** tested by the CI after phase 4, see there.

### Phase 2: Saving, and what is behind `master` (done)

1. Second level of prefetching, with sampling (3.4)
2. Write zeros at once, for C++17 (3.11)
3. Mask for `ZERO_PADDING`, then combined with the byte permutation (3.5)
4. Sorted ranges for indexed vectors (3.6)
5. Prefetching when loading in C++17, and no zeros before the copies of `rtree` nodes (3.11)
6. `vector<bool>` in blocks when loading (3.8)

**Needs** phase 0. **Done when** nested scattered strings take under 2 ms and `deep-nesting`
executes at most 2% more instructions. `padded-zero-padding` has no limit in `exceptions.txt` any
more. In C++17 at `-O3`, loading `recs` takes no longer than with `master`. Step 4 only stays if
both workloads with indexed vectors get faster in the complete benchmark.

**Result.** "Before" is commit `2a0b913`, the end of phase 1. Each workload ran on its own.

| Benchmark | Before | After | Instructions |
|---|---:|---:|---:|
| `nested-strings save`, C++26 | 4.5 ms | 1.8 ms | 121% |
| `nested-strings-shuffled save`, C++26 | 6.1 ms | 3.7 ms | 121% |
| `padded-zero-padding save`, C++26 | 3.1 ms | 1.2 ms | 5% |
| `padded-zero-padding save`, C++17 | 4.4 ms | 3.2 ms | 43% |
| `indexed-vectors save`, C++26 | 41 ms | 9.3 ms | 98% |
| `indexed-vectors-in-turns save`, C++26 | 16 ms | 6.6 ms | 85% |
| `bools load`, C++26 | 0.84 ms | 0.05 ms | 6% |
| `bools load`, C++17 | 2.5 ms | 0.05 ms | 2% |
| `recs load`, C++17, `-O3` | 1.01 ms | 0.84 ms | 101% |

Without another option, the numbers are for `-O2`. `deep-nesting` executes 0.2% more
instructions. `recs load` at `-O3` takes 0.86 ms with `master`.

**Rule 2:** these operations report `SLOWER`. Only `raw-pointers` takes longer, by about 1%.

| Operation | Instructions | Why |
|---|---:|---|
| `nested-strings`, `nested-strings-shuffled save`, C++26 | +21 to 23% | the second level of prefetching |
| `raw-pointers`, `raw-pointers-deep-check save`, C++26 | +1.6% | the same looks for scattered blocks; step 4 changed what the compiler keeps in registers |
| `hash-map-strings save`, C++26, `-O3` | +1.8% | only in this benchmark file, not in a program of its own |
| `indexed-vectors-in-turns save`, C++17 | +8 to 11% | only if the heap returns the vectors in another order |
| `recs load`, C++17 | +1.3% | one prefetch for each element |

**Different from the prototype:**

- The second level of prefetching has to look at a sample of the blocks: if they are close to
  their container, loading them ahead made saving 10 to 30% slower.
- The sorted ranges are not one array, but one for vectors in ascending order and several small
  ones for the others, which are merged. One array alone is slow if vectors and pointers take
  turns.
- Writing zeros at once only was faster at `-O3` when the other case, a context without a buffer,
  was not inlined.
- Prefetching when loading is not for raw pointers, for Clang and for elements of more than 256
  bytes. There, it took up to 20% longer.
- **Dropped:** the nodes of an `rtree` are still copied to a buffer that is filled with zeros.
  Without the zeros, `rtree-file save` took 0.52 instead of 0.54 ms, which is not more than the
  noise.
- `vector<bool>` is checked in blocks in every build, not only with reflection: C++17 gains most.
  A vector with a single `bool` can take 0.3 ns longer.

**Tests:** every step has new cases. Deliberate mistakes in each step showed that the tests notice
them. For step 6, 450,000 buffers with random changes gave the same results and messages before
and after.

**Single measurements can mislead.** The best time of one process differs by up to 20% from the
next one, for the same program. Compare 20 or more processes of each version in turns. If only the
code layout has changed, `strings save` at `-O3` still differs by 4% in both directions.

**MSVC and 32 bits:** tested by the CI after phase 4, see there.

### Phase 3: Files (done)

1. `cista::file` through memory below a limit (3.7)
2. No `msync()` in the destructor of `mmap`, see decision 2
3. Saving directly into the mapping with the size pass, only if it gains time in the complete
   benchmark, and `recs-new-buffer` does not change (3.11)

**Needs** phase 0. **Done when** `recs-mmap` takes under 5 ms, `recs-file` takes at most 60% of
today's time, peak memory has a documented bound, a full disk is still reported, and content
before the new data does not change the alignment.

**Result.** "Before" is commit `63fe583`, the end of phase 2. The first two rows are from
`runtime.cc`, which overwrites the same file each time. The others save the data of its workloads
to a new file.

| Saving, `-O2` | Before | After |
|---|---:|---:|
| `recs-file` | 3.5 ms | 1.5 ms |
| `recs-mmap`, C++26 | 12 ms | 1.5 ms |
| `recs-mmap`, C++17, new file | 12 ms | 4.0 ms |
| `recs`, 48 MB, to a `cista::file` | 27 ms | 16 ms |
| `recs`, 48 MB, to a `cista::mmap`, C++26 | 91 ms | 16 ms |
| `strings` to a `cista::file` | 5.5 ms | 3.8 ms |
| `strings` to a `cista::mmap`, C++26 | 51 ms | 3.9 ms |
| `nested-strings` to a `cista::file`, C++17 | 17 ms | 11 ms |
| `hash-map-strings` to a `cista::file` | 4.3 ms | 1.7 ms |
| `raw-pointers` to a `cista::file` | 11 ms | 5.6 ms |
| `raw-pointers`, 33 MB, to a `cista::file` | 99 ms | 36 ms |

**Memory:** the cache of a file has at most 4 MB, as before. Pointers that wait until the end need
at most 16 MB more. Saving strings to a file of 151 MB took 1.2 MB instead of 4.2 MB. For a graph
with 250,000 nodes and 8 edges each, it was 38 instead of 34 MB, and 34 instead of 17 MB if all
edges lead to earlier nodes.

**Rule 2:** these operations report `SLOWER`. None of them takes longer.

| Operation | Instructions | Why |
|---|---:|---|
| `recs-mmap save`, C++26 | +73 to 84% | it is written like a file now; what this saves is in the system, where nothing is counted |
| `indexed-vectors-in-turns save`, C++17 | +1 to 2% | depends on the order of the vectors on the heap |

**Different from the plan:**

- **Step 1 is not a copy of the whole file in memory.** This was slower for data in one block: a
  hash map with numbers took 1.5 instead of 1.1 ms. Counting the bytes first made files above the
  limit 2 to 14% slower. Instead, the existing cache has larger blocks, and a large array is
  copied block by block when its offsets are set, not written, read and written again. This works
  in every build and for files of every size.
- **Pointers to objects wait until the end,** as in a buffer. This was not in the plan. The cache
  makes it possible. Only the first 2^20 pointers wait, because each needs 16 bytes.
- **Step 3 does not write into the mapping, but into the file,** with the cache of step 1, and maps
  it afterwards. This avoids the page faults of a new mapping, needs no size pass, and reports a
  full disk, which would end the program with a signal otherwise. A mapping with unused space is
  written to as before: many small objects can be saved into one mapping, and system calls for
  each of them would be slower.
- **Dropped:** growing with `mremap()`. It gained 1 to 7% in some cases and nothing in others.

**Found on the way:**

- **Fixed:** with `WITH_INTEGRITY`, a full disk ended the program instead of throwing an
  exception, because `serialization_context::checksum()` was `noexcept`.
- **Fixed after phase 3:** `cista::offset::vector` and `cista::raw::vector` got their memory from
  `malloc()`. Elements with an alignment of more than 16 were not aligned in the object, only in
  the buffer. Now such vectors use aligned memory, and all others still use `malloc()`. With
  libc++, hash tables had the same problem, because `CISTA_ALIGNED_ALLOC` was `malloc()` there.
  Saved bytes, type hashes and, with GCC, the machine code of the benchmarks have not changed.
  Cista++ still has the problem.
- **Fixed after phase 3:** on Windows, `cista::file` threw an exception if it had to fill a gap of
  16 bytes or more, which an alignment of 32 or more can need. Now it fills gaps of any size.
  Cista++ still has the problem.

**What made measurements wrong:**

- ext4 starts to write a file to the disk when it is closed, if it was overwritten. Remove the
  file before each run, or compare only runs that do the same.
- `memcpy()` and `pwrite()` take 3 to 8 times as long if the target is 1 to 31 bytes ahead of the
  source modulo 4096. So the same program can be fast or slow, depending on what `malloc()` returns.
- At `-O3`, a larger function in `file.h` made operations slower that have nothing to do with it,
  because GCC limits how much it inlines. Paths that are rarely used are now out of line.
- The instructions of `indexed-vectors-in-turns save` depend on the addresses of the heap: the same
  C++17 program needed 114 to 121 million. With `setarch -R`, which turns off random addresses, they
  stay the same.

**Tests:** new cases for large arrays at any position, for files that are larger than the cache,
for a disk that is full at any point, and for mappings with other content, with and without unused
space. Deliberate mistakes in each step showed that the tests notice all that change a result or a
limit.

**MSVC and 32 bits:** tested by the CI after phase 4, see there. On Windows, a file has no cache, so
only step 2 changes something there. The two fixes after phase 3 were first tested on Linux, with
replacements for the Windows functions and for the allocator of MSVC. The CI has confirmed them.

### Phase 4: Hash tables (done)

1. `reserve()`
2. Copying by slot, only under the conditions of section 3.3, see decision 1
3. Cleaning up deleted slots in place, only if inserting and deleting does not get slower
4. Huge pages for container blocks from 4 MB on, like the buffers

**Done when** `hash-map copy` takes at most 10% of today's time, and no other hash map benchmark
has become slower. In the prototype, finding a key took 7% more instructions. This did not happen
again: `find-hit` and `find-miss` execute exactly as many as before.

**Result.** "Before" is commit `077baa3`, the end of phase 3. Medians at `-O2` in C++17:

| Operation | Before | After | Step |
|---|---:|---:|---|
| `hash-map copy` | 7.7 ms | 0.13 ms | 2 |
| `hash-map copy-with-deleted` | 10.7 ms | 1.1 ms | 2 |
| `hash-map-strings copy` | 13 ms | 4.6 ms | 2 |
| `hash-map insert` | 4.2 ms | 3.5 ms | 2 |
| `hash-map insert-new-memory` | 8.6 ms | 6.3 ms | 2, 4 |
| `hash-map insert-erase-large` | 33 ms | 28 ms | 3 |
| `hash-map refill-large` | 47 ms | 38 ms | 3 |
| `vector push-back-new-memory` | 12.8 ms | 5.5 ms | 4 |
| a vector that grows to 20,000,000 numbers | 203 ms | 43 ms | 4 |
| a hash map that grows to 4,000,000 entries | 199 ms | 144 ms | 4 |

The commit messages have longer times for the same operations, because the computer was busy then.

**Saved bytes:** after many inserts and deletes, a large table has 262,143 instead of 524,287
slots, and all of them are saved. Copies are never larger than before.

**Rule 2:** these operations report `SLOWER`. None of them takes longer.

| Operation | Instructions | Why |
|---|---:|---|
| `hash-map insert-erase-large` | +4 to 12% | entries are hashed again, but the table is half as large |
| `hash-map refill-large`, `-O3` | +6% | the same |
| `string-short sort`, `-O2` | +5% | GCC translates `std::sort` in another way, no code of the library |

In one of the four builds (C++17, `-O2`), `deep-nesting save` took 10% and `recs-raw load` 5%
longer, with the same number of instructions. The machine code of `deep-nesting save` is the same,
only its address changed. With `-falign-functions=64`, both differences are gone.

**Different from the plan:**

- **Step 2 has two more conditions.** A table that has been loaded is not copied by slot, because
  pointers are hashed by their address, which is another one after loading. Only the copy finds
  such keys. And a table that comes from a buffer can have the same key twice; its copy does not.
- **Step 3 is only for tables of 4 MB or more with at most 5 of 8 slots in use.** Smaller tables fit
  into the cache of the CPU. There, inserting and deleting took 20 to 50% longer with the smaller
  table. With the limit of Abseil, 25 of 32 slots, large tables were slower as well. `reserve()`
  cleans up tables of any size. So the example of section 3.3 still has 4,095 slots for 1,000
  entries. A copy of it is small.
- **One more step: code for rare cases is out of the way when saving and loading.** See below.

**Found on the way, and fixed:**

- If copying an entry threw an exception, the entries copied before and their memory were lost.
- If an allocation failed, the table had already lost its entries, and its destructor read memory
  that it does not own.

**What made something slower:** saving uses a hash table for pointers that do not wait. The new code
of the hash table changed what GCC inlines at `-O3`. Operations that do not need the table executed
up to 26% more instructions (`msg-new-buffer save`), and `strings load` 11% more. The benchmark of
the containers does not show this. So after each change in a container, compare `runtime.cc` as
well, at `-O2` and `-O3`. Now this code is out of line, and `runtime.cc` reports no `SLOWER` in any
of the four builds.

**Tests:** `hash_table_copy_test.cc` has cases for `reserve()`, for copies with deleted slots, after
loading, with exceptions and failed allocations, and for tables that change for a long time. Of 38
deliberate mistakes, the tests notice 37. The last one only costs time. About 280,000 manipulated
tables were loaded and changed without a crash or a lost key.

**MSVC, Windows and 32 bits:** the CI has tested phases 1 to 4 on Windows with MSVC, in C++17 with
64 and 32 bits, and all tests pass. Nothing in the library had to change for that, only three tests:

- MSVC does not pass elements with an alignment of 4096 bytes by value. So `resize(n, x)` of a
  vector does not compile there for such elements. The test also leaves this call out with 32 bits,
  where smaller alignments may have the same problem.
- `windows.h` defines `near` as an empty macro, so no variable can have this name.
- On Windows, `cista::file` cannot be opened with `"w"`, only with `"r"`, `"r+"` and `"w+"`.

### Phase 5: `rtree`

1. SSE for `intersects()` and `contains()`, scalar code for all other types
2. The same for `choose_least_enlargement()`, if a measurement confirms the gain
3. Optional: build a tree from a complete list

**Done when** search takes at most 60% of today's time and the trees are identical, also with NaN.

### Phase 6: Compile time

Remove the four headers from everything that `serialization.h` includes. This waits for the
next breaking release (decision 3). **Done when** the header takes under 1 s and the
wide-struct benchmark has not become slower.

Phases 2 to 6 do not depend on each other.

## 6. Decisions

Decided on 2027-01-01, as recommended:

1. **A copied hash map may be saved with other bytes than today.** Copied by slot, it is saved
   like the original. If the original has deleted slots, or a larger capacity than a new table
   with these entries, the entries are inserted again. So a copy is never saved with more bytes
   than today. Done in phase 4.
2. **The destructor of `mmap` no longer waits for the disk.** `sync()` stays for callers who
   need it. This weakens a guarantee: after a power failure, the file can be incomplete. It
   has to be in the release notes. Done in phase 3; section 8.1 of the
   [implementation document](cpp26-implementation.md) has the text.
3. **Users include `<chrono>`, `<complex>` and `<ostream>` themselves** only from the next
   breaking release on.
4. **No second format with 32-bit offsets for now.** See below for how a policy could do it.

### 6.1 32-bit offsets as a policy

**A policy for the pointer type exists already.** `basic_vector<T, Ptr>`,
`hash_storage<T, Ptr, …>`, `basic_string<Ptr>` and `basic_unique_ptr<T, Ptr>` take the pointer
as a template parameter, and `cista::raw` and `cista::offset` are two choices for it. A
pointer with 32 bits compiles as a third one. That alone is not enough:

- **It cannot be used to build data.** From an object on the stack to its memory on the heap,
  the offset did not fit into 32 bits, and neither did it from a small heap block to one of
  4 MB. The program crashed. It can only be used for data in a buffer of less than 2 GB.
- **It saves little.** The containers have spare bytes after the pointer, which are part of the
  format:

| | Today | Only the pointer changed | Without spare bytes |
|---|---:|---:|---:|
| `vector` | 24 | 20 | 16 |
| `unique_ptr` | 16 | 12 | 8 |
| `string` | 16 | 16 | 16 |
| one entry of `recs` | 112 | not measured | 104 |
| one entry of `forest` with its `leaf` | 40 | not measured | 32 |

**So the policy belongs to saving, not to the user's types.** You would build with
`cista::offset` as today, save with a policy, and load another type:

```cpp
auto const buf = cista::serialize<mode, cista::compact>(value);
auto const* p = cista::deserialize<cista::compact_t<rec>, mode>(buf);
```

The engine can generate `compact_t<rec>` from `rec`, with the same member names
(`define_aggregate`). A test with GCC 16 did this for nested structs, strings, vectors and
`unique_ptr`. Without reflection, users would need a policy parameter in each of their types.

What it would take:

- compact containers that can only be read
- saving field by field, because structs with pointers can no longer be copied as a block, and
  an error if an offset does not fit
- the width of the offset in both type hashes, so that no loader mixes up the two formats
- a generated type has no member functions, base classes or private members

It pays for data with many small objects (20% less for `forest`), not for structs like `recs`
(5% less, strings and tags included).

## 7. How this was measured

- Pinned to one core, best of 3 to 15 runs, instructions in user space. The desktop was in
  use: read differences in time below 10% as equal.
- One CPU and one compiler. Non-temporal stores, files and page faults can behave
  differently on a server.
- Most data sets have 60,000 to 2,000,000 elements. The times of section 3.7 are for the
  page cache, not for the disk.

Sources: [Abseil, rehash at 25/32](https://pigweed.googlesource.com/third_party/github/abseil/abseil-cpp/+/6ab5b0aad86dc08d257f6b567611c231c6b8ac31%5E%21),
[rkyv, pointer width](https://docs.rs/rkyv),
[SIMD in R-trees, Rayhan and Aref](https://par.nsf.gov/servlets/purl/10549647)
