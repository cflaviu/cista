# Cista and C++26: Improvements Plan

**Status:** implemented (section 3 lists what is left) · **Branch:** `reflection` ·
**Compiler scope:** GCC 16, with C++17 kept working ·
**Builds on:** [`cpp26-reflection-plan.md`](cpp26-reflection-plan.md)

The plan closed two gaps against the original plan and made the engine easier
to read and extend. References like "8.8" point to sections of the original
plan.

## 1. Rules

1. No existing type hash or schema hash changes, and no buffer changes, except
   where the engine wrote wrong bytes (2.4).
2. No workload executes more instructions than the C++17 release (`1d45f71`),
   and the engine stays within `tools/bench/targets-engine.txt`.
3. User overloads keep working without changes, including overloads that spell
   out `std::map<cista::hash_t, unsigned>&`.

## 2. What was done

### 2.1 One description per container

`cista/engine/container_model.h` says for every container where it keeps its
children, what types they have, and which numbers it converts itself:

```cpp
template <typename... T>
struct container_model<variant<T...>>
    : model_of<storage_kind::tagged, type_list<T...>,
               type_list<typename variant<T...>::index_t>> {};
```

Pointer reachability, "verbatim when saving", "verbatim when loading", skipping
of children and unused storage are all derived from it. Before, each of them had
its own list of containers.

### 2.2 One type hash algorithm

`type_hash<T>()` and `type_hash_v<T>` computed the same value with two copies of
the algorithm. Now every type is described once, as data: a list of steps, with
one rule per container (`detail::type_hash_rule`). One function
(`detail::hash_type`) reads the steps, during constant evaluation and at run
time.

- With GCC 12 or newer the hash is a constant in every language mode, not only
  with reflection. Type graphs that are too large for constant evaluation are
  hashed at run time. Clang and MSVC compute the hash once at run time. Clang
  instantiates every function that a constant expression names, so a large type
  graph would hit a compiler limit instead of the fallback. MSVC is untested.
- The code of a type is only its table, so a type needs less code and compile
  time (2.8).
- `DEEP_CHECK` tells types apart by an address instead of their type hash.
- `static_type_hash` stays separate: it combines in another order and gives
  other values.

### 2.3 Files

| File | Content |
|---|---|
| `engine/container_model.h` | Return types of Cista's overloads, container descriptions |
| `engine/save_analysis.h` | What saving may skip, search in the type graph, error messages |
| `engine/load_analysis.h` | What loading may skip |
| `engine/byte_range.h` | A range of bytes in an object |
| `serialization.h` | The public functions, the contexts and the code that runs |

- The long functions are split into named steps (`clear_unserialized`,
  `serialize_members`, `deserialize_members`, `check_enum_members`).
- Named types: `type_hash_map_t` (public), `serialize_result_t`,
  `convert_result_t`, `check_state_result_t`, `deserialize_result_t`,
  `recurse_result_t`.
- `detail::static_array<T, ^^function>()` replaces five hand-written copies that
  turn a `std::vector` of the constant evaluator into a `std::array`. It is not
  `std::define_static_array` because of the GCC bug in 3.6.
- `serialization_context::compare` is gone. Nothing called it.

### 2.4 Errors found on the way

| Error | Now |
|---|---|
| The engine wrote `duration<double>` and `time_point`s with a floating point representation without converting them for `SERIALIZE_BIG_ENDIAN`; loading converted them, so the value was wrong. The two lists of 2.1 had drifted apart | Converted, as in the C++17 release |
| `cstring` had no type hash, and `std::pair` only a static one: `WITH_VERSION` did not compile | Both have both |
| Since the first C++26 commit, `type_hash` gave other values than the release for structs with a C array of one element (`int a[1]`) and for structs whose `cista_members()` returns C arrays. In the C++26 builds, `static_type_hash` was wrong for the first kind, too | The values of the release, pinned by tests for all hash functions |

### 2.5 Error messages with a member path (8.8)

```
cista: app::graph::edges[]::second[]::f (type app::foo) has no serializer;
implement cista_members() or serialize() for it, or mark it
[[=cista::attr::reflect]]
```

- `[]` is an element or the content of a container with one type, `::first` and
  `::second` are the parts of a pair, `<1>` is the second type of a tuple or
  variant.
- If a member keeps an aggregate from having standard layout, the message names
  the member.
- The search only runs for types that may reach a raw pointer. A type without a
  serializer always counts as one.
- Reflection builds only. Loading does not report such types, as before.

### 2.6 Tests

- `test/container_model_test.cc` finds the aliases in `cista::offset` with
  reflection. A new one fails the test until it is listed there and has a model
  and both type hashes. Checked by removing entries and by adding an alias.
- `fuzz/extension_types.cc` covers strict enums and flags, the schema hash,
  extension types, bit-fields, `skip` and `ZERO_PADDING` with malformed
  buffers. Checked by removing the enum check and the zeroing: it finds both.
  GCC replay only, because Clang cannot parse annotations.
- Four compile-fail tests for the messages of 2.5. Every compile-fail test is a
  target of its own, so they run in parallel.

### 2.7 Checks that do not slow down the hot paths

Whether GCC inlines a small checking function depends on unrelated code in the
same file. Two hints in `cista/attributes.h` remove most of that dependency:

- `CISTA_COLD` keeps functions that only throw out of line, so a check costs a
  comparison. This applies to `verify` and the overflow checks.
- `CISTA_FLATTEN` inlines everything that `buf::write` calls. Without it, the
  first change made saving 15–20% slower at `-O2`.

### 2.8 Measurements

Instructions per operation in millions, GCC 16.2, `-O2`,
`tools/bench/runtime.cc`. "Engine before" is the committed result before this
plan. The saved bytes are the same in all four columns.

| Workload | | C++17 release | C++17 now | Engine before | Engine now |
|---|---|---:|---:|---:|---:|
| recs | save | 164.4 | 97.4 | 74.9 | 67.1 |
| recs | load | 421.5 | 124.5 | 86.4 | 55.1 |
| forest | save | 257.1 | 217.5 | 72.1 | 65.6 |
| forest | load | 219.5 | 58.5 | 41.0 | 20.0 |
| strings | save | 37.1 | 24.4 | 29.7 | 24.4 |
| strings | load | 68.8 | 37.4 | 45.2 | 32.4 |
| hash-map-strings | save | 18.9 | 14.1 | 14.4 | 12.9 |
| hash-map-strings | load | 34.5 | 20.9 | 24.5 | 18.5 |

No workload is slower than before, at `-O2` or `-O3`, in either mode.
`tools/bench/results-engine.txt` has all rows.

Compiling the wide-struct benchmark, in 10⁹ compiler instructions:

| | Release | Before | Now |
|---|---:|---:|---:|
| C++17 `-O0` | 270.3 | 115.7 | 116.9 |
| C++17 `-O2` | 212.8 | 120.7 | 120.9 |
| C++26 `-O0` | – | 16.4 | 16.8 |
| C++26 `-O2` | – | 23.7 | 23.6 |

The same for a file that only computes the type hashes of these structs, at
`-O2`. "Before" is the first version of 2.2 (`ab17658`):

| | Release | Before | Now |
|---|---:|---:|---:|
| GCC, C++17 | 64.3 | 68.0 | 26.8 |
| GCC, C++26 | – | 25.5 | 13.9 |
| Clang 23, C++17 | 74.1 | 77.4 | 22.8 |

With GCC, the code of this file went from 111 kB (C++17) and 95 kB (C++26) to
11 kB. The benchmark programs of the engine stayed byte-identical.

### 2.9 Verification

- GCC 16.2: C++26 with the engine (also conservative mode, without compile-time
  type hashes, with packs, with the legacy backend) and C++17; the single
  header with the engine, with packs and as C++17.
- Clang 23 with `-Weverything -Werror`: C++17, single header, C++26.
- All tests under valgrind without errors, 21 compile-fail tests, 8 fuzz targets
  with 5,001 inputs each under ASan and UBSan.

## 3. Not done

- The GCC bug of 3.6 is reported upstream (GCC PR 127002) but not fixed; the
  workaround stays.
- The CI workflow has not run on GitHub. This needs access to an account.
- MSVC was not built.
