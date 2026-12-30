With GCC 16 and `-std=c++26 -freflection`, Cista can now read types with static reflection. The compiler knows every member, its offset and its padding, so Cista works out at compile time what saving and loading can leave out. More types work without `cista_members()`.

C++17 remains the minimum, and C++17 builds get faster, too. Plain structs work as before. The serialized format stays the same, with two small exceptions; "Compatibility" below has the details.

The details are in two documents that are part of this pull request:

- **[C++26 reflection engine][doc]**: [how to start][doc-start], how it works, what changes for existing code, and its limits
- **[Performance report][report]**: all measurements against `master`, and how to reproduce them

## What you get

**In every build, C++17 included**

- Saving is on average 1.7× and loading 3.8× as fast as on `master` (GCC 16, `-O2`). The median save gains less, 1.3×. Two saves in the benchmark are slower than before, one with GCC and one with Clang; the [summary of the report][report-summary] names them.
- Wide structs compile several times as fast.
- Type hashes are compile-time constants with GCC 12 or newer and the default hash function, so a `static_assert` can [pin a wire format][doc-hashes].
- `mode::ZERO_PADDING` gives [deterministic output][doc-padding].
- Loading checks more: the structure of an `rtree`, the size of a `bitvec`, and strings and pointers inside a `cista::strong`. A type that Cista cannot read is now a compile error when loading, not only when saving.
- Two bugs are fixed: `u16string` and `u32string` could be written misaligned, so that the buffer failed to load, and an `rtree` did not compile with `SERIALIZE_BIG_ENDIAN`.

**In C++26, with or without reflection**

- Structs with more than 128 members, empty base classes or C arrays [work without extra code][doc-types].

**With reflection**

- Saving is on average 2.5× and loading 7.3× as fast as on `master`. The median save gains 1.7×.
- [Annotations][doc-annotations] cover private members, base classes with data and bit-fields, members to skip, and enums whose values are checked.
- [Member names][doc-names] are available for printing and at compile time, and a schema hash notices renamed members.
- Error messages name the path to the member that cannot be saved or loaded.

Schema evolution (`since{N}`, `migrate`) is included as a prototype for flat structs.

## Compatibility

**Serialized data.** For every type that Cista could read before, type hashes and bytes stay the same, with two exceptions: the misaligned wide strings mentioned above, and unused `rtree` entries, which carry no data. Valid buffers from `master` still load, and `master` loads the new ones. `test/golden` guards the format: it holds type hashes and buffers of about 100 types, written by an older commit of `master` (1d45f71).

**Source code.** Some code needs a change, in C++17 builds too. Examples are explicit specializations of `type_hash`, structs with bit-fields, and loading types that Cista cannot read. With reflection, custom `serialize` and `deserialize` functions must follow a few extra rules. `cista::hashing` returns other values for `char` arrays (but not for ordinary string literals) and for structs with C-array members, which matters if you store these hashes. [Changes for existing code][doc-changes] has the complete list and what to do in each case.

**Which build uses what.** The `cista` CMake target stays at C++17 and never adds `-freflection`. Projects that already compile as C++26 with GCC 16 switch to a new implementation without a flag: it reads members with structured binding packs and has no reflection features. `CISTA_NO_REFLECTION` and `CISTA_NO_BINDING_PACKS` turn the two C++26 implementations off. Clang and MSVC always use the C++17 implementation.

The library has no new dependencies. The version goes from 0.7 to 0.8.

## How to review

The diff is large: about 19,800 added lines in 130 files. About 7,700 of them are in the headers, 8,700 in tests and 1,500 in the documents. `to_tuple.h` is generated, so review `tools/to_tuple_generator` instead.

The commits, grouped by topic in the order in which they are easiest to read:

| Topic | Commits |
|---|---|
| Aligned wide strings, appending to a buffer without zero-filling it first | f91db77, 258b72c |
| Safety net: golden files and benchmarks | 82411df, fab64e3 |
| Reading members through reflection or binding packs | ed883c3 |
| Hashing and printing C arrays by value | d82b602, e262e2e |
| Type hashes at compile time | cc0d8b7 |
| The engine: what saving and loading can leave out | c2af058 |
| Stricter checks, reliable detection of user overloads | 25d9f8e, 49ef3ca, a47b074 |
| Fewer writes when saving an `rtree` | 6954641 |
| Fuzz replay, CI workflow, two test fixes | 3d41190, 5883141, 104b773, 98e9213 |
| Documents | ffb6963, 5a4f778 |
| Build fixes for Clang and MSVC, benchmarks counted with callgrind, faster padding lookup | 99b0433 |
| Linux workflow on GCC 16 and Clang 23 | 7534e20 |

These parts deserve the closest look:

- **`engine/save_analysis.h` and `engine/load_analysis.h`** decide which work is skipped. A mistake here could write wrong data or leave out a check.
- **`engine/overload_query.h`** finds out whether a user has written a function for a type. The analyses must never skip such a function.
- **`type_hash/type_hash.h`** was largely rewritten and must still return the same hashes, because they are stored in existing buffers.
- **`serialization.h`** has the largest changes that affect every build, C++17 included.

[Reading a type][doc-reading] and [Engine][doc-engine] explain the design, and [Decisions][doc-decisions] gives the reasons for choices that may look odd in the diff.

## Testing

- **Run locally on Linux:** all test programs with GCC 16 (reflection, binding packs, C++26 without either, C++17) and the C++17 tests with Clang 23, all without failures. This includes valgrind, sanitizers, tests for code that must not compile, and a replay of the fuzz targets with the engine. [Tests][doc-tests] lists every configuration with its result.
- **Existing tests** were only extended. None of their expectations changed.
- **Exchanging buffers with `master`** works in both directions, in C++17 and with reflection. This was tried by hand with strings, vectors, hash maps, `unique_ptr` and an `rtree` with and without deleted entries.
- **Switching all analyses off** (`CISTA_ENGINE_CONSERVATIVE`) must not change the output. The tests run in this configuration, too.
- **Not working yet:** MSVC. The Windows workflow fails, because MSVC rejects three `static_assert`s in the new `test/arity_test.cc`. No test has run with MSVC so far.

The new workflow `cpp26.yml` adds nine jobs: seven GCC 16 configurations, the fuzz replay, and the benchmarks. The benchmark job compares with `master` and fails if a workload executes over 5% more instructions, or if the engine misses its own instruction targets. It counts with callgrind, because GitHub's machines do not offer the instruction counters of the CPU.

The existing Linux workflow moves from GCC 15 and Clang 22 to GCC 16 and Clang 23, including clang-format. CI no longer builds with the older versions. The GCC jobs now run in the `gcc:16` image, because Ubuntu 26.04 only packages a pre-release of GCC 16. The Windows workflow is unchanged.

## Limits

- The C++26 implementations support GCC only, and reflection in GCC 16 is new. If it causes trouble, `CISTA_NO_REFLECTION` is the way back.
- libFuzzer needs Clang, so the engine is only tested with a fixed set of mutated inputs, not with a search for new ones.
- Including the header takes about twice as long in C++26 as in C++17, mostly because of the larger standard headers. This is the same on `master`.

[Known limits][doc-limits] has the complete list.

## Merging

Please use a merge commit if possible. The documents name commit [`6954641`](https://github.com/cflaviu/cista/commit/6954641) as the one that was measured and tested locally. The only later changes to the headers are in 99b0433. Squashing or rebasing would leave that hash out of the history of `master`.

[doc]: https://github.com/cflaviu/cista/blob/reflection/docs/cpp26-implementation.md
[doc-start]: https://github.com/cflaviu/cista/blob/reflection/docs/cpp26-implementation.md#2-getting-started
[doc-types]: https://github.com/cflaviu/cista/blob/reflection/docs/cpp26-implementation.md#3-supported-types
[doc-annotations]: https://github.com/cflaviu/cista/blob/reflection/docs/cpp26-implementation.md#4-annotations
[doc-names]: https://github.com/cflaviu/cista/blob/reflection/docs/cpp26-implementation.md#5-names-and-printing
[doc-hashes]: https://github.com/cflaviu/cista/blob/reflection/docs/cpp26-implementation.md#6-hashes-and-versions
[doc-padding]: https://github.com/cflaviu/cista/blob/reflection/docs/cpp26-implementation.md#7-deterministic-output
[doc-changes]: https://github.com/cflaviu/cista/blob/reflection/docs/cpp26-implementation.md#8-changes-for-existing-code
[doc-reading]: https://github.com/cflaviu/cista/blob/reflection/docs/cpp26-implementation.md#9-reading-a-type
[doc-engine]: https://github.com/cflaviu/cista/blob/reflection/docs/cpp26-implementation.md#10-engine
[doc-tests]: https://github.com/cflaviu/cista/blob/reflection/docs/cpp26-implementation.md#12-tests
[doc-limits]: https://github.com/cflaviu/cista/blob/reflection/docs/cpp26-implementation.md#13-known-limits
[doc-decisions]: https://github.com/cflaviu/cista/blob/reflection/docs/cpp26-implementation.md#154-decisions
[report]: https://github.com/cflaviu/cista/blob/reflection/docs/cpp26-performance-report.md
[report-summary]: https://github.com/cflaviu/cista/blob/reflection/docs/cpp26-performance-report.md#1-summary
