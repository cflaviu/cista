# Cista and C++26: Research and Development Plan

**Status:** implemented on the branch (section 15) · **Revision:** 5 (2026-11-27) · **Branch:** `reflection` · **Compiler scope:** GCC only, for now

This document is a plan for turning Cista into a C++26 library built around
static reflection (P2996 and related papers). Every C++17 user keeps exactly
the same behaviour and the same wire format.

Revision 3 changed the direction of the plan. Reflection is now the centre of
the design, and the target is the fastest code Cista can generate, not parity
with today's code. Revision 4 limits the new work to GCC (section 0).

The plan is based on experiments, not only on reading the papers. GCC 16.2 and
Clang 23.1 are installed on the development machine. GCC 16 ships reflection
(`-std=c++26 -freflection`). Two prototypes exist, and both apply cleanly to
`1d45f71`:

- [`cpp26-reflection-prototype.patch`](cpp26-reflection-prototype.patch)
  (141 lines): member access without tuples, for reflection and for packs.
- [`cpp26-reflection-advanced-prototype.patch`](cpp26-reflection-advanced-prototype.patch)
  (958 lines, includes the first one): the reflection engine described in
  section 6. The full test suite passes with it on five configurations
  (3.11).

Terms used throughout:

- **Legacy backend:** today's C++17 code. It counts members by probing
  aggregate initialisation (`arity.h`) and reads them through a generated
  ladder of structured bindings (`to_tuple.h`).
- **Pack backend:** C++26 structured bindings that introduce a pack (P1061),
  `auto& [...p] = t;`. This is not reflection. GCC 16 has it without
  `-freflection`.
- **Reflection engine:** a compile-time model of each type, built with
  `std::meta` (P2996), plus the analyses and the code generation that use
  it. It needs GCC 16 with `-freflection`.
- **Verbatim type:** a type whose serialized bytes are exactly its in-memory
  bytes in a given mode. Copying its parent already serializes it
  completely, and loading it needs no work.

---

## Table of contents

0. [What changed in revisions 3 and 4](#0-what-changed-in-revisions-3-and-4)
1. [Executive summary](#1-executive-summary)
2. [State of C++26 (November 2026)](#2-state-of-c26-november-2026)
3. [Experiments and findings](#3-experiments-and-findings)
4. [How Cista reflects types today](#4-how-cista-reflects-types-today)
5. [Goals, non-goals and invariants](#5-goals-non-goals-and-invariants)
6. [Target architecture](#6-target-architecture)
7. [Component-by-component plan](#7-component-by-component-plan)
8. [New capabilities](#8-new-capabilities)
9. [Build system, CI and tooling](#9-build-system-ci-and-tooling)
10. [Testing and verification strategy](#10-testing-and-verification-strategy)
11. [Phased roadmap](#11-phased-roadmap)
12. [Risk register](#12-risk-register)
13. [Open decisions for the maintainers](#13-open-decisions-for-the-maintainers)
14. [Appendices](#14-appendices)
15. [Implementation status](#15-implementation-status-revision-5)

---

## 0. What changed in revisions 3 and 4

### Revision 4: GCC only, for now

The maintainers decided that the new work targets GCC only for the time
being. What follows from that:

- **Two compilers in scope:** GCC 16 with `-std=c++26 -freflection` for the
  reflection engine, and GCC in C++17 mode for the legacy backend.
- **The legacy backend is not touched** on any compiler. Clang and MSVC
  users of today's code keep exactly what they have, and the existing CI
  jobs for them stay as they are.
- **No new work for Clang or MSVC:** no Clang pack jobs, no `clang-p2996`
  job, no portability work for annotations or superset types on other
  compilers.
- **The pack backend loses its main reason,** which was upstream Clang. It
  stays in the plan in a smaller role: the fallback on GCC 16 when
  reflection is switched off (`CISTA_NO_REFLECTION`, or C++26 without
  `-freflection`). GCC 16's reflection is new, so an escape hatch that still
  compiles wide structs quickly has value. Dropping it is decision 13.1.
- **Back-porting the engine's analyses to packs is closed** (13.3). On GCC,
  anyone who can use packs can turn reflection on.
- **Risks removed:** differences between compilers. **Risk accepted:** the
  engine is tested on one compiler, and a GCC bug cannot be cross-checked
  on another implementation (section 12).

The Clang measurements in section 3 are kept as a record. Nothing depends
on them any more.

### Revision 3: reflection first

**Direction.** Revision 2 put the pack backend first and used reflection only
for types that packs cannot read. That design reads members faster at compile
time, but it generates the same code as today. Revision 3 makes reflection
the primary backend and uses it to **analyse** types, not only to list their
members. The analyses remove work that today's code does on every call.

Measured with the advanced prototype against today's code built as C++17
(GCC 16.2, `-O2`, output bytes identical in every case, details in 3.12 and
3.13):

| What | Today (C++17 legacy) | Reflection engine |
|---|---|---|
| Save 2 M plain structs (80 MB) | 46 ms | 14 ms |
| Load them | 11 ms | nothing to do |
| Save 500 k `unique_ptr` nodes | 75 ms (29–108 ms across runs) | 5 ms |
| Save a 78-byte message with `WITH_VERSION` | 786 ns | 27 ns |
| Load it | 779 ns | 7 ns |
| Compile 30 wide structs at `-O2` (CPU time / code size) | 66 s / 203 KB | 6.0 s / 75 KB |

**New in revision 3**

- The reflection engine: a compile-time type model, four analyses, and a
  serializer that skips what the analyses rule out (section 6).
- An advanced prototype and its measurements (3.11–3.16).
- A new roadmap order: the engine comes before extension types (section 11).
- New risks and decisions that come with the engine (sections 12 and 13).

**Changed from revision 2**

| Revision 2 said | Revision 3 |
|---|---|
| Plain aggregates use packs for member access even when reflection is on | With reflection on, the engine reads every type. It classifies a type before it reads it, which is how it avoids the pitfalls of a naive replacement (6.3). The full test suite passes this way. |
| Packs and reflection are equally fast, so reflection is not needed for speed | True for member access alone. With analysis, reflection is ahead of packs: 26% less compile time at `-O2`, less than half the code, and less work at run time (3.12, 3.13). |
| Goal: generated code the same as today | Goal: faster than today. Today's code does redundant work that the engine removes (3.12). |
| Fix-up pruning is a Phase 4 feature for loading | It is the core of the engine and applies to saving and loading (6.4). |
| `type_hash` stays a run-time computation | It becomes a compile-time constant with the same values (3.14). |

**Errors found in revision 2 and its prototype**

- `struct D : B {}`, with all data in the base, lost the members of `B` in
  reflection builds. A string in `B` was written without its characters.
  No test covers this. Both patches are fixed (3.5).
- Revision 2 said the pack backend accepts C-array members. Only saving had
  been tested. Loading did not compile on any backend. The advanced patch
  fixes it for all C++26 backends (3.5).

**Kept from revision 2**

- The wire-format invariants and the golden corpus (5.1, 10.2).
- The pack backend, as a fallback (see revision 4 above for its role).
- The split between superset types and extension types (5.1).
- Every correction revision 2 made to revision 1. Among them: compile-time
  member offsets do not make the code faster (re-measured in 3.12), and
  `cista_member_offset` cannot be replaced mechanically (7.9).

---

## 1. Executive summary

**Problem.** Cista's reflection is a C++17 trick with hard limits:

- aggregates only;
- at most 128 members;
- no base classes, not even empty ones;
- no bit-fields;
- no member names;
- no private members without the hand-written `cista_members()`;
- type hashing needs default-constructible types;
- type names are cut out of `__PRETTY_FUNCTION__`;
- wide structs are very expensive to compile.

It also cannot see what a type contains, so the generated code does work
that is not needed:

- every integer member is written twice when saving (once in the block copy
  of its parent, once on its own);
- every `unique_ptr` target is entered into a hash map, even when the type
  graph has no pointer that could ever look it up;
- every member is visited when loading, even when nothing has to be
  converted or checked;
- `WITH_VERSION` recomputes the type hash with a `std::map` on every call.

**Proposal.** Three backends, selected by feature-test macros.

1. **Reflection engine (C++26 with `std::meta`), the primary backend.** It
   builds a compile-time model of each type and analyses it: which parts
   are verbatim, whether a non-owning pointer is reachable, where the
   padding is, what the type hash is. The serializer is generated from the
   result. It also adds what was impossible before: member names, base
   classes with data, private members, annotations.
2. **Pack backend (C++26 without reflection), the fallback.** Same behaviour
   as legacy, fast to compile, none of the analyses. It is what a GCC 16
   build uses when reflection is switched off.
3. **Legacy backend (C++17).** Unchanged, on every compiler.

The new work targets GCC only for now (section 0).

**Key findings (section 3):**

| # | Finding |
|---|---------|
| F1 | The advanced prototype passes the full test suite on five configurations: GCC C++17 legacy (267/267), GCC C++26 packs, Clang C++26 packs, GCC reflection engine, GCC reflection engine with the compile-time type hash (268/268 each). |
| F2 | The engine's output is byte-identical to today's on every benchmark workload and on the `graph` test type. Type hashes are identical. Revision 2's result also holds: six configurations of two compilers produce the same bytes when objects are built in zeroed storage with `CISTA_ZERO_OUT`. |
| F3 | For wide structs, compiling serialize + deserialize at `-O0` takes 76 s and 4.0 GB with the legacy backend, and 3.5–5 s with any C++26 backend. The cost was `std::tuple`, not the member counting. |
| F4 | Run time: on three container workloads the engine saves 2–15× faster and loads 1.7–9.6× faster than today's code, and executes 2.1–47× fewer instructions when saving. Loading a vector of plain structs becomes a constant-time operation. A versioned small message is saved 29× faster (3.12). |
| F5 | Compile time and code size at `-O2`: the engine needs 6.0 s for the wide-struct benchmark, against 8.0 s for packs and 66 s for legacy. It emits 75 KB of code, against 164 KB and 203 KB (3.13). |
| F6 | `type_hash` can be computed at compile time with the same values as today (checked on 8 types, including recursive ones). `static_assert(cista::type_hash_v<graph> == 0x226b2558b4431676)` compiles, so a change to the wire format can become a compile error (3.14). |
| F7 | A naive reflection backend changes behaviour in at least six ways. Two of them silently drop base-class members, and one of those was in the prototypes until this revision. The engine classifies types first (3.5, 6.3). |
| F8 | Cista has four overloadable customisation points for (de)serialization. The engine must detect all four before it skips anything. Missing one crashed a test (3.7). |
| F9 | GCC 16.2 has a bug: `std::define_static_array` returns the same array for function-local classes with the same name and shape. A workaround exists (3.6). |
| F10 | Only GCC 16 can compile the engine today. Upstream Clang 23.1 and MSVC have no reflection. This matches the decision to target GCC only for now. |

**Roadmap (section 11):** Phase 0 infrastructure and golden corpus → Phase 1
reflection core (member access, type model, pack fallback) → Phase 2
optimisation engine → Phase 3 extension types → Phase 4 new serialization
features → Phase 5 release. Phases 0–2 deliver every number in the table of
section 0.

---

## 2. State of C++26 (November 2026)

### 2.1 Standard

C++26 was finalised in March 2026. The papers that matter here:

| Paper | Content | Use in Cista |
|---|---|---|
| **P1061R10** Structured bindings can introduce a pack | `auto& [...p] = t;` (only inside templates) | Pack backend: member access without the ladder and without tuples |
| **P2996R13** Reflection for C++26 | `^^`, `std::meta::info`, splicers `[: :]`, `<meta>` queries (`nonstatic_data_members_of`, `bases_of`, `offset_of`, `identifier_of`, `define_aggregate`, …) | Reflection engine |
| **P1306R5** Expansion statements | `template for (constexpr auto m : …)` | Iterating reflected members |
| **P3394R4** Annotations | `[[=value]]`, `annotations_of` | Field options (`skip`, `since`, …) |
| **P3491R3** `define_static_{string,array}` | Compile-time data in static storage | Names (see 3.6 for arrays) |
| **P3293R3** Splicing a base-class subobject | `obj.[:base:]` | Base-class support |
| **P3560R2** Error handling in reflection | `std::meta::exception` at compile time | Diagnostics |
| **P2741R3** User-generated `static_assert` messages | Computed message strings | Error messages that name the member |

The reflection papers were voted in at Sofia (June 2025). Code generation
(token injection, P3294 and successors) is not in C++26 and continues in SG7
for C++29. `define_aggregate` is the only generative facility.

### 2.2 Implementations

| Toolchain | Binding packs | Reflection |
|---|---|---|
| **GCC 16.2** (verified locally) | Yes (`__cpp_structured_bindings = 202411`) | Yes with `-freflection` (`__cpp_impl_reflection = __cpp_lib_reflection = 202603`) |
| GCC 15 (used in CI) | Not checked. GCC PR 117783 is fixed, but the first release was not confirmed. | No |
| **Upstream Clang 23.1** (verified locally) | Yes | No (`^^int` is a parse error) |
| Upstream Clang 21, 22 (22 is used in CI) | Yes according to the Clang status page; not run locally | No |
| Bloomberg `clang-p2996` fork | Not checked | Yes (`-freflection-latest`) |
| MSVC | No information found | No |
| nvcc / CUDA | No | No |

Only the GCC rows are in scope for now (section 0). The other rows are kept
for the day that changes.

Facts verified on GCC 16.2 that affect detection:

- Without `-freflection`, `__cpp_impl_reflection` is not defined, even with
  `-std=c++26`.
- `__has_include(<meta>)` is true even with `-std=c++17`, so it cannot be used
  to detect reflection.
- `__cpp_expansion_statements` (202506) is defined in C++26 mode without
  `-freflection`.

### 2.3 Spelling differences to watch

- libstdc++ 16 spells the annotation filter `annotations_of_with_type(r, ^^T)`.
  Other implementations and blog posts use other spellings. Keep every
  `std::meta` call behind one internal layer (6.2).
- `display_string_of` output is implementation-defined. It must never feed a
  hash.

---

## 3. Experiments and findings

All experiments ran on `HEAD` (`1d45f71`) in a scratch copy, with GCC 16.2.0
and Clang 23.1.2. Compile times are CPU seconds, at `-O0` unless a table
says otherwise. The machine was under load, so treat small differences as
noise.

Sections 3.1–3.10 were measured for revision 2 with the member-access
prototype. Sections 3.11–3.16 are new and use the advanced prototype.
Clang is out of scope since revision 4. Its rows are kept as a record.

### 3.1 Test suite, member-access prototype

The member-access prototype adds a pack backend and a reflection backend to
`to_tuple.h` and `for_each_field.h`. The legacy code is untouched and is
selected when neither feature is available.

| Configuration | Backend | `cista-test` | `cista-test-single-header` |
|---|---|---|---|
| GCC 16.2, `-std=c++17` | legacy | 267/267 ¹ | not run |
| GCC 16.2, `-std=c++26 -freflection`, unpatched | legacy | 268/268 | not run |
| GCC 16.2, `-std=c++26` | packs | 268/268 | not run |
| GCC 16.2, `-std=c++26 -freflection` | reflection | 268/268 | 268/268 |
| Clang 23.1, `-std=c++26` ² | packs | 268/268 | 268/268 |

¹ One test case needs `<ranges>` and is compiled out in C++17.
² Built with `-Wno-error`. Clang 23 adds `-Wlifetime-safety-*` warnings to
`-Weverything`, and they fire in `test/bitvec_test.cc`. This is unrelated to
the patch.

For revision 3 the patch got the base-class rule of 3.5. The reflection row
was run again with it (268/268). The single-header rows were not.

### 3.2 Wire compatibility (F2)

A test type `graph` (vector of `unique_ptr<node>`, `hash_map<string,int64>`,
`optional`, `variant`, `array`, `chrono::seconds`, self-referencing `ptr`) was
serialized in six configurations:

- GCC C++17 legacy;
- GCC C++26 legacy;
- GCC C++26 packs;
- GCC C++26 reflection;
- Clang C++17 legacy;
- Clang C++26 packs.

All six gave the same `type_hash` (`226b2558b4431676`), the same
`static_type_hash` (`143b925a69ff3c8a`) and the same bytes for
`WITH_VERSION | WITH_INTEGRITY` (306 bytes) and `WITH_STATIC_VERSION`
(298 bytes).

The bytes only matched after the objects were built in zeroed storage and
the code was compiled with `CISTA_ZERO_OUT`. Without that, two Clang builds
of the same source produced different buffers. The cause is uninitialised
padding and unused hash-map slots, which Cista copies into the buffer as they
are (section 8.3). The type hashes always matched.

### 3.3 Compile time of member access (F3)

Benchmark: 30 structs with 8–100 members each (integers, floats,
`offset::string`, `offset::vector<int>`), one operation per struct.

GCC 16.2:

| Operation | Legacy | Packs | Reflection |
|---|---|---|---|
| Headers only | 2.4 s | 2.3 s | 2.4 s |
| `hashing<T>` | 14.8 s | 1.6 s | 2.0 s |
| `type_hash<T>()` | 9.9 s | 1.8 s | 2.3 s |
| `static_type_hash<T>()` | 5.5 s | 5.5 s | 4.4 s |
| `equal_to<T>` | 17.8 s | 15.4 s | 15.9 s |
| `serialize` | 36.2 s / 1.9 GB | 2.0 s / 0.32 GB | 2.2 s / 0.34 GB |
| `serialize` + `deserialize` | 60.8 s / 3.7 GB | 2.6 s / 0.35 GB | 2.8 s / 0.35 GB |

Clang 23.1:

| Operation | Legacy | Packs |
|---|---|---|
| Headers only | 1.4 s | 1.4 s |
| `hashing<T>` | 8.4 s | 1.4 s |
| `type_hash<T>()` | 8.5 s | 1.5 s |
| `serialize` | 21.8 s / 2.2 GB | 1.5 s / 0.20 GB |
| `serialize` + `deserialize` | 65.3 s / 4.1 GB | 1.8 s / 0.21 GB |

What the numbers show:

- **The tuple is the cost.** With the pack backend but the old
  `to_ptr_tuple` + `std::apply` path, `serialize` still took 19.7 s. Calling
  the callback directly on the pack took 2.0 s.
- `static_type_hash` and `equal_to` did not improve because the prototype
  does not touch them. They still build tuples
  (`tuple_representation_t`, `tuple_equal`). Phase 1 changes them.
- For member access alone, packs and reflection are equally fast. The
  engine goes further (3.13).
- Debug object size follows: the `serialize` object file on Clang shrank from
  13.8 MB to 0.63 MB.
- On Cista's own test suite the structs are small and the build time does not
  change (about 220 CPU seconds in every configuration).

A second benchmark (150 structs, `for_each_field` only) gave the same
picture: about 42 s and 3.8 GB with the legacy backend on GCC, 114 s and
5.2 GB on Clang, and 1–2 s with packs or reflection.

For reflection, the member list must be computed once per type and stored in
a variable template. Asking `nonstatic_data_members_of` again for every
member index was as slow as the legacy backend (43 s).

### 3.4 Generated code of member access

A file with one `serialize` and one `deserialize` call was compiled at `-O2`
with GCC:

- Reflection vs legacy: the instruction streams are identical.
- Packs vs legacy: 16,732 vs 16,568 bytes of code (+1%).

Runtime member offsets (`offset_between`) are already folded to constants by
the optimiser. Computing them with `std::meta::offset_of` does not make the
code faster (measured again in 3.12).

This compares member access only. With the engine the generated code is
different and smaller (3.12, 3.13).

### 3.5 Behaviour on edge-case types (F7)

"Naive reflection" means replacing the ladder by
`nonstatic_data_members_of` + splices and nothing else.

| Type | Legacy | Packs | Naive reflection |
|---|---|---|---|
| 200 members | error (limit 128) | **accepted** | **accepted** |
| Empty base class, e.g. `struct T : E { int a, b; }` | error (member count off by one) | **accepted**, 2 fields | **accepted**, 2 fields |
| Base class with data, derived class with data | error | error | **accepted, base members silently dropped** |
| All data in one base, `struct D : B {}` | error (member count) | **accepted**, the members of `B` | **accepted, the members of `B` silently dropped** |
| Member that is a C array, `struct T { int a[3]; int b; }` | error (member count wrong) | `to_tuple`, hashing and saving work; **loading does not compile** ¹ | error (an array is not a class) |
| Top-level C array, `to_tuple(int[3])` | 3 elements | 3 elements | **error** |
| Top-level `std::array<int,3>` via `to_tuple` | 3 elements | 3 elements | **1 element** (the internal array) |
| Anonymous struct member | error | error | **accepted** as a nested struct |
| Anonymous union member | error | error | `to_tuple` accepts it; `type_hash` then fails |
| Bit-field | error (`std::tie`) | error | error |
| Reference member | rejected by `to_tuple_works_v` (not standard-layout) | same | same |

¹ Revision 2 listed this row as accepted. It had tested saving only. The
generic load hooks instantiate `std::numeric_limits` for the array type,
which is an error on every backend. The advanced patch handles array
members explicitly when saving and when loading. With it, a struct with an
array of strings, an array of integers and an array of vectors round-trips
on the engine and on both pack builds, with the same 152-byte buffer.

Conclusions:

- Packs match the legacy backend on every type the legacy backend accepts.
  They accept three more kinds of type as they are (more than 128 members,
  empty bases, all data in one base) and a fourth with the fix above
  (C-array members). In each case the result is the obvious one.
- Naive reflection has two regressions (top-level C arrays, `std::array`)
  and two data-loss cases.
- So the engine must classify a type before it reads its members (6.3).

The second data-loss case was in both prototypes until this revision. A
`struct D : B {}` with an `int` and a `string` in `B` was serialized as 24
bytes instead of 69: the string's characters were missing, and no test
noticed. Both patches now use the rule of structured bindings (all data
members are direct members of one class of the hierarchy). The engine and
the pack backend then agree on this type, and the reachability analysis
sees a pointer in `B`.

### 3.6 GCC 16.2 bug in `define_static_array` (F9)

```cpp
#include <meta>
template <typename T> int sum(T& t) {
  int r = 0;
  template for (constexpr auto m : std::define_static_array(
      std::meta::nonstatic_data_members_of(^^T, std::meta::access_context::unchecked())))
    r += t.[:m:];
  return r;
}
int f1() { struct S { int a_; int b_; }; S s{1, 2}; return sum(s); }
int f2() { struct S { int a_; int b_; }; S s{3, 4}; return sum(s); }
int main() { return f1() * 10 + f2(); }
// g++-16 -std=c++26 -freflection:
// error: invalid use of non-static data member 'f1()::S::a_'   (inside sum<f2()::S>)
```

- The two member reflections compare unequal, as they should. A single
  `std::meta::info` used as a template argument gives distinct
  specialisations, but their symbols are identical, so the assembler rejects
  the code ("symbol ... is already defined") if both are emitted. A template
  that takes a member reflection must also take the class as a type parameter
  (as `shared_bytes_v<T, M>` does).
- **Cause:** the mangling of a data member reflection leaves out the function
  that encloses a local class. `define_static_array` finds its array by the
  mangled name, so the second class gets the array of the first.
- It showed up at once in Cista's tests, which use many function-local
  structs called `serialize_me`.
- **Workaround:** build a `std::array<std::meta::info, N>` in a `consteval`
  function and store it in an `inline constexpr` variable template. This is
  correct on the repro and as fast as `define_static_array`.
- **Upstream:** already reported by someone else as
  [PR 127002](https://gcc.gnu.org/bugzilla/show_bug.cgi?id=127002) (NEW, checked
  2026-12-24). A draft patch is in comment 5; it waits for a decision on the
  mangling. Keep the workaround and the regression test until a fixed GCC is
  the minimum version.

### 3.7 Other reflection pitfalls (F8)

1. **Captured reflection values.** A lambda that captures a
   `std::span<const std::meta::info>` becomes `consteval`, and its call then
   fails ("is not a constant expression"). Reach reflection values through a
   variable template, never through a capture.
2. **Empty structs.** `std::array<std::meta::info, 0>::operator[]` does not
   compile in libstdc++ 16. Empty types such as `std::ratio<1>` reach this
   through `chrono::duration`. Guard with `if constexpr (N != 0)`.
3. **Annotation values must be structural.**
   `[[=tag{"vector"}]]` is accepted but cannot be read back. Use
   `[[=tag{std::define_static_string("vector")}]]` or a fixed-size character
   array.
4. **Anonymous entities.** `identifier_of` throws for unnamed structs and
   unions. Check `has_identifier` first.
5. **Lvalue arguments.** Cista's serializer callbacks take `auto&` and
   receive a pointer. A first tuple-free version passed `&p` (a prvalue) and
   did not compile. The fix is trivial. The lesson is about measuring: the
   failed compile "finished" in 2 s and looked like a speed-up until the exit
   code was checked.
6. **Every customisation point counts.** The first version of the engine
   probed the three hook functions and skipped loading for a type that
   looked like plain data. `test/std_vector_test.cc` overloads
   `deserialize` itself for `std::vector`. The overload was no longer
   called and the test crashed. All overloadable entry points must be
   probed (6.5).
7. **Forward declarations.** `containers/rtree.h` re-declares the generic
   `serialize` with `void`. When the return type became a tag, every call
   was ambiguous. User code can contain the same line.
8. **A missing rule can compile.** The compile-time type hash treated a
   container without a rule as a plain struct and hashed its private
   members. This compiled for some containers and failed for others, deep
   inside the library. A missing rule must be a clear compile error (7.5).

### 3.8 Pre-existing issues found on the way

- **`test/nvec_test.cc` does not compile in C++20 mode.** It uses
  `std::views::zip` (C++23) behind `#if defined(__cpp_lib_ranges)` (C++20).
  GCC 16 defaults to C++20 when no `-std` flag is given, and CMake's
  `cxx_std_17` only sets a minimum. CI does not see it today because GCC 15
  defaults to C++17. The guard should be `__cpp_lib_ranges_zip`.
- **Buffers are not deterministic** (3.2, 8.3).
- **Clang 23 `-Weverything`** fails on `test/bitvec_test.cc` (3.1).
- **`variant` and big-endian loading.** `convert_endian_and_ptr` for
  `variant<T...>` is declared with the template parameters
  `<Ctx, Fn, T...>`. `Fn` cannot be deduced, so the overload is never
  selected and the index is not converted on load. This was found by
  reading the code and was not reproduced. It can only matter with
  `SERIALIZE_BIG_ENDIAN` and an index type wider than one byte.
- **`buf::write` writes every byte twice** (zero-fill, then copy), see 3.12
  and 7.14.

### 3.9 Type names without `__PRETTY_FUNCTION__`

A small `consteval` builder (walk `parent_of`, skip anonymous namespaces)
reproduced `canonical_type_str<T>()` for four of five test types
(`ns::E`, an enum in an anonymous namespace, `ns::W<int>::G`, `double`). The
fifth differed only in spacing (`unsigned char` vs the legacy `unsignedchar`,
which strips all spaces). Five types are not enough to trust it for hashing
(7.6).

### 3.10 Tooling

`clang-format` 23.1.2 with the repository's `.clang-format` formats `^^T`,
`[: … :]`, `template for` and `auto& [... p]` without damage. CI uses
clang-format-22, which still has to be checked.

### 3.11 The advanced prototype (F1)

[`cpp26-reflection-advanced-prototype.patch`](cpp26-reflection-advanced-prototype.patch)
adds the following on top of tuple-free member access. Section 6 explains
each item.

1. **Customisation detection.** The generic `serialize`, `deserialize`,
   `convert_endian_and_ptr`, `check_state` and `recurse` return a tag type
   instead of `void`. A `decltype` probe then tells whether a type is
   handled by the generic code or by an overload.
2. **Verbatim analysis** for saving and for loading, computed per type and
   per mode in a `consteval` function over the reflected members.
3. **Direct member loop.** The generic `serialize` and `deserialize` iterate
   the reflected members themselves with `template for`, skip verbatim
   members at compile time, and take member offsets from
   `std::meta::offset_of`.
4. **Pointer reachability analysis.** A `consteval` walk over the type
   graph decides whether a non-owning pointer can be reached from the root
   type. If not, the serialization context does no pointer bookkeeping.
5. **Compile-time type hash** `cista::type_hash_v<T>`, used for
   `WITH_VERSION` when `CISTA_CT_TYPE_HASH` is defined.
6. **C-array members** are saved and loaded element by element by the
   generic code, without going through `to_tuple` or the hooks. This part
   is not guarded and also repairs the pack backend (3.5).

Items 2–5 are guarded by `__cpp_impl_reflection`. Other builds compile the
same files and take today's paths.

| Configuration | Backend | `cista-test` |
|---|---|---|
| GCC 16.2, `-std=c++17` | legacy | 267/267 |
| GCC 16.2, `-std=c++26` | packs | 268/268 |
| Clang 23.1, `-std=c++26` (`-Wno-error`) | packs | 268/268 |
| GCC 16.2, `-std=c++26 -freflection` | reflection engine | 268/268 |
| GCC 16.2, `-std=c++26 -freflection -DCISTA_CT_TYPE_HASH` | reflection engine + compile-time type hash | 268/268 |

Limits of this evidence:

- The last row proves that the compile-time hash is consistent between
  saving and loading for every type in the suite. It does not prove that
  the value equals today's run-time hash for every type. That is checked
  separately for 8 types (3.14). The prototype has compile-time rules for
  15 class templates (the strings, `vector`, `unique_ptr`, `array`, `pair`,
  `hash_storage`, `variant`, `tuple`, `optional`, `indexed`, `strong`,
  `chrono::duration`, `chrono::time_point`) and none for the rest of
  Cista's containers.
- The single-header target was not rebuilt with the advanced patch.
- Verbatim analysis treats types with `cista_members()` as opaque.

### 3.12 Run time (F4)

Machine: AMD Ryzen 7 7840HS (laptop), GCC 16.2, `-O2 -DNDEBUG`, one pinned
core, best of three runs. "Today" is unpatched `HEAD` built with
`-std=c++17`. "Engine" is the advanced patch built with
`-std=c++26 -freflection -DCISTA_CT_TYPE_HASH`. Both serialize into a
reused `cista::buf<std::vector<std::uint8_t>>` with `cista::offset` types.

Workloads:

| Name | Root type | Size |
|---|---|---|
| pods | `vector<pod>`, 2 M elements; `pod` has 9 scalar members (40 bytes) | 80 MB |
| recs | `vector<rec>`, 300 k elements; `rec` has 2 integers, a `string`, a `vector<uint32_t>` of 8, a `double`, a nested struct and an `array` of 2 nested structs | 43 MB |
| forest | `vector<unique_ptr<leaf>>`, 500 k elements; `leaf` has 4 integers | 20 MB |
| msg | one struct with 3 integers, a 30-character `string` and a nested struct | 78 bytes |

The engine's output had the same size and the same FNV hash as today's in
every row.

Wall time:

| Workload | Mode | Save: today → engine | Load: today → engine |
|---|---|---|---|
| pods | `NONE` | 45.7 → 14.1 ms (3.2×) | 10.9 ms → 0 |
| recs | `NONE` | 21.1 → 10.6 ms (2.0×) | 39.5 → 4.1 ms (9.6×) |
| forest | `NONE` | 75.1 → 5.0 ms (15×) | 2.2 → 1.4 ms (1.7×) |
| forest | `DEEP_CHECK` | 78.7 → 5.0 ms (16×) | 4.5 → 2.6 ms (1.8×) |
| msg | `NONE` | 44 → 21 ns (2.0×) | 75 → 28 ns (2.7×) |
| msg | `WITH_VERSION` | 786 → 27 ns (29×) | 779 → 7 ns |
| msg | `WITH_VERSION \| WITH_INTEGRITY` | 879 → 106 ns (8.3×) | 827 → 75 ns (11×) |

Timing on this machine is noisy. In other runs the forest baseline was
between 29 and 108 ms, which puts the ratio between 5.9× and 19×, and the
per-call times of `msg` moved by about ±10 ns. Instruction counts do not
have this problem.

Instructions executed per operation (`perf stat`, user space, a separate
program with the same types):

| Workload | Operation | Today (C++17) | Engine | Ratio |
|---|---|---|---|---|
| pods | save | 263.6 M | 5.6 M | 47× |
| pods | load | 160.0 M | 93 | – |
| recs | save | 135.0 M | 63.3 M | 2.1× |
| recs | load | 195.5 M | 41.4 M | 4.7× |
| forest | save | 225.5 M | 62.9 M | 3.6× |
| forest | load | 81.9 M | 23.5 M | 3.5× |
| msg | save | 391 | 267 | 1.5× |
| msg | load | 370 | 126 | 2.9× |
| msg `WITH_VERSION` | save | 7,933 | 311 | 26× |
| msg `WITH_VERSION` | load | 7,787 | 111 | 70× |

Where the gain comes from. The same counts with one analysis switched off:

| Workload | Operation | Engine | Without verbatim skipping | Without pointer elision |
|---|---|---|---|---|
| pods | save | 5.6 M | 151.6 M | 5.6 M |
| pods | load | 93 | 284.0 M | 93 |
| recs | save | 63.3 M | 100.2 M | 63.3 M |
| recs | load | 41.4 M | 182.1 M | 41.4 M |
| forest | save | 62.9 M | 89.4 M | 178.3 M |
| forest | load | 23.5 M | 62.0 M | 23.3 M |

What the numbers show:

- **Verbatim skipping** removes the per-element work for anything that is
  plain data. For `pods`, saving is one block copy and loading is a bounds
  check.
- **Pointer elision** removes one hash-map insertion per `unique_ptr`. It
  is the main gain for `forest`.
- **The direct member loop** matters too. Even with verbatim skipping off,
  the engine executes 42% fewer instructions than today on `pods` (151.6 M
  against 263.6 M). The callback through `for_each_ptr_field` is gone.
- **Compile-time offsets do not matter at `-O2`.** Replacing
  `std::meta::offset_of` with the run-time `offset_between` in the engine
  gave exactly the same instruction count (151,649 k on `pods`). Revision
  2's statement stands. The engine uses constant offsets anyway, because
  they help unoptimised builds and cost nothing.
- **`WITH_VERSION` was dominated by the hash.** Today every call builds a
  `std::map` and default-constructs every member type. A function-local
  `static` cache, which needs no reflection, removes almost all of it too
  (36 ns per save in a run where the engine took 32 ns). What the
  compile-time constant adds is in 3.14.

Debug builds (`-O0`) gain more, because nothing is left to the optimiser:

| Workload | Save: today → engine | Load: today → engine |
|---|---|---|
| pods | 1055 → 16 ms | 1361 ms → 0 |
| recs | 419 → 61 ms | 517 → 59 ms |
| forest | 516 → 56 ms | 224 → 52 ms |
| msg | 969 → 234 ns | 954 → 195 ns |
| msg `WITH_VERSION` | 10.7 → 0.32 µs | 10.6 → 0.25 µs |

What is left. In a profile of the engine saving `forest`, the largest cost
that is not the copy itself is `std::vector::resize` and its zero-fill in
`buf::write` (about a fifth of the samples, setup included). Every appended
block is zero-filled and then overwritten. This is not a reflection topic,
but it is the next thing to fix (7.14).

### 3.13 Compile time and code size (F5)

Benchmark: 30 structs with 50–80 members each (76% scalars, 8% `string`,
6% `vector<uint32_t>`, 6% nested struct, 4% `vector` of nested struct), one
`serialize` and one `deserialize` per struct. CPU seconds, peak memory and
size of the text section.

| Backend | `-O0` | `-O2` |
|---|---|---|
| Legacy, GCC, `-std=c++17` ¹ | 76.2 s / 4.0 GB / 8.3 MB | 66.4 s / 3.3 GB / 203 KB |
| Packs, GCC ¹ | 4.9 s / 354 MB / 354 KB | 8.0 s / 408 MB / 164 KB |
| Packs, Clang ¹ | 3.5 s / 221 MB / 340 KB | 7.1 s / 226 MB / 303 KB |
| Reflection, member access only | 5.0 s / 365 MB / 429 KB | 8.7 s / 437 MB / 183 KB |
| **Reflection engine** | **4.1 s / 347 MB / 124 KB** | **6.0 s / 358 MB / 75 KB** |

With `WITH_VERSION`:

| Backend | `-O0` | `-O2` |
|---|---|---|
| Reflection, member access only | 6.0 s / 393 MB / 574 KB | 10.9 s / 451 MB / 225 KB |
| Reflection engine + compile-time type hash | 4.6 s / 347 MB / 127 KB | 6.6 s / 364 MB / 75 KB |

¹ Single runs, started in parallel. The other rows are the best of three.

- The analyses cost less compile time than the code they remove. The
  engine is the fastest configuration on GCC at both optimisation levels.
- The compile-time type hash adds 0.5–0.7 s for 30 wide types and removes
  the `std::map` code from the binary.
- Code size falls by a factor of 2.4 to 4.5 against member access alone,
  because skipped members generate no code at all.

### 3.14 Compile-time type hash (F6)

`cista::type_hash_v<T>` computes today's `type_hash<T>()` algorithm during
constant evaluation. It works on types, not on values: there are no
instances, no `std::map` and no `T{}`. The `done` map becomes a
`std::vector` of pairs that lives only at compile time.

Checked against the run-time function on 8 types:

- `graph` (3.2), its `node`, and `big`;
- a recursive `tree` with `raw::ptr<tree>` and `vector<unique_ptr<tree>>`;
- `misc`, a struct with an enum, `strong`, `pair`, `tuple`, `hash_set`,
  `time_point`, `bool`, `char`, `indexed`, `indexed_vector` and `void*`;
- `vector<misc>`, `int` and `double`.

All 8 are equal. These two lines compile:

```cpp
static_assert(cista::type_hash_v<graph> == 0x226b2558b4431676ULL);
static_assert(cista::type_hash_v<big>   == 0x9103626bc6f9fa06ULL);
```

What a compile-time value gives that a run-time cache does not:

- A project can pin the hash of its root types with `static_assert`. A
  change that breaks the wire format then fails to compile.
- Types that are not default-constructible get a type hash.
- No `std::map`, no static initialisation guard and no container
  constructors in the binary.

Open points:

- `canonical_type_str` has to be `constexpr`. The prototype marks it so
  when the standard library has `constexpr std::string`.
- A user overload `type_hash(T const&, hash_t, std::map&)` is a run-time
  function. The engine must detect it (6.5) and fall back to the run-time
  hash, cached in a function-local `static`.
- Each container template needs a compile-time rule that mirrors its
  run-time overload. A golden test must compare the two for every
  container (10.2).

### 3.15 Layout model

A separate experiment computes a flat list of leaf subobjects for a type at
compile time: offset, size and kind of every scalar, through nested
structs, base classes and C arrays (`bases_of`, `offset_of`, `size_of`).
Two results follow from the list.

**Padding ranges** as constants:

| Type | Size | Padding found |
|---|---|---|
| `struct { u8; u64; u16; u32; u8; }` | 32 | `[1,+7) [18,+2) [25,+7)` |
| A struct with a 2-byte base, a `u64` and an array of two 16-byte structs | 48 | `[2,+6)` |
| A struct with a `u32`, a string, a vector, a `double` and the first struct | 88 | `[4,+4) [57,+7) [74,+2) [81,+7)` |
| `offset::vector<int>` | 24 | none (Cista fills it by hand) |

A `zero_padding(t)` function that expands these ranges with `template for`
produced the expected bytes. This is the basis for deterministic output
(8.3).

**Bitwise equality.** A type with no padding whose leaves are all integers
or enums can be compared with one `memcmp`. For a 40-byte key with 12
members, `cista::equal_to` took 6.3 ns per comparison and `memcmp` took
2.4–2.9 ns on data that fits in the cache (2.2–2.7×). On 320 MB of data the
gain shrank to 1.2–1.9× and the timings were noisy. Hash-map lookups are
the place where this matters.

### 3.16 What needs reflection and what does not

To keep the claims exact:

| Technique | Needs reflection? |
|---|---|
| Verbatim skipping | Not in principle. It needs the list of member types, which a pack can provide. Reflection is needed as soon as the type has bases or private members. Prototyped with reflection only. |
| Direct member loop | No. A pack can be expanded in place in the same way. |
| Pointer reachability | In practice yes. It is a graph search with a visited set over a type graph that can be cyclic (`node` → `vector<unique_ptr<node>>` → `node`). In `consteval` code this is 50 lines with a `std::vector<std::meta::info>`. With templates it needs type-list sets and care with incomplete types. |
| Compile-time type hash | Not in principle, for the same reason as verbatim skipping. Prototyped with reflection only. |
| Padding ranges, bitwise equality | Yes. Member offsets are not constant expressions without reflection. |
| Member names, bases, private members, annotations | Yes. |
| Customisation detection | No. It is independent of the backend and is in every build. |

The plan implements the engine with reflection only. Whether the pack
backend should later get a reduced version is decision 13.3.

---

## 4. How Cista reflects types today

### 4.1 Inventory

| Component | File | Mechanism | Limits |
|---|---|---|---|
| Member count | [`reflection/arity.h`](../include/cista/reflection/arity.h) | SFINAE probe of `T{instance, instance, …}` | Counts initialisers: a base counts as one, a C array as N |
| Member access | [`reflection/to_tuple.h`](../include/cista/reflection/to_tuple.h) | Generated `if constexpr (a == N) { auto& [p1..pN] = t; return std::tie(...); }` ladder | ≤128 members; no bit-fields |
| Opt-in override | `cista_members()` | User returns `std::tie(...)` of anything, including base subobjects | Manual |
| Eligibility | `to_tuple_works_v` | `has_cista_members ∨ (aggregate ∧ standard_layout ∧ ¬polymorphic ∧ ¬union)` | Heuristic |
| Iteration | [`reflection/for_each_field.h`](../include/cista/reflection/for_each_field.h) | `std::apply` over `to_tuple` / `to_ptr_tuple` | The tuple is the compile-time cost (3.3) |
| Member index | [`reflection/member_index.h`](../include/cista/reflection/member_index.h) | Runtime: default-construct `T`, compare addresses | Not `constexpr` |
| Printing | [`reflection/printable.h`](../include/cista/reflection/printable.h) | `CISTA_PRINTABLE(cls, "names"...)` | Names typed by hand |
| Comparison | [`reflection/comparable.h`](../include/cista/reflection/comparable.h) | Macros over `to_tuple` | — |
| Type names | [`type_hash/type_name.h`](../include/cista/type_hash/type_name.h) | Slice `__PRETTY_FUNCTION__`/`__FUNCSIG__` and strip `struct`, `const`, spaces | Compiler-specific |
| Runtime type hash | [`type_hash/type_hash.h`](../include/cista/type_hash/type_hash.h) | Recursive over values, `std::map` for cycles, **needs `T{}`** | Default-constructibility |
| Static type hash | [`type_hash/static_type_hash.h`](../include/cista/type_hash/static_type_hash.h) | `constexpr`, member types from `decltype(to_tuple(T{}))`, non-canonical `type_str` | Builds a tuple type; needs `T{}` |
| Value hashing | [`hashing.h`](../include/cista/hashing.h) | `for_each_field` | — |
| Equality | [`equal_to.h`](../include/cista/equal_to.h) | `tuple_equal(to_tuple(a), to_tuple(b))` | Two tuples per comparison |
| Member offsets | [`cista_member_offset.h`](../include/cista/cista_member_offset.h) | `offsetof`; for non-standard-layout types a cast on a null pointer | The fallback is formally undefined behaviour |
| Generic (de)serialization | [`serialization.h`](../include/cista/serialization.h) | `for_each_ptr_field` + runtime `offset_between(origin, member)` | Visits every member; writes every integer again; always tracks pointers (3.12) |
| Containers | `bitset.h`, `bitvec.h`, `nvec.h`, `pair.h` | `cista_members()` | Fine as they are |

Note that `cista::array` is an alias for `std::array`, and the `serialize`,
`type_hash` and `static_type_hash` overloads for it are part of the wire
format.

### 4.2 Data flow

```
user type T ──► to_tuple_works_v<T>? ──► to_tuple(T&) ──► std::tie(...)
                                           │
          ┌────────────────────────────────┼──────────────────────┐
          ▼                                ▼                      ▼
  for_each_ptr_field              for_each_field            tuple_representation_t
  (serialize / recurse)           (hashing, type_hash)      (static_type_hash)
                                  to_tuple directly: equal_to, comparable
```

Two things follow:

- `to_tuple` is public API and must keep returning a tuple.
- The internal consumers do not need the tuple. They only need "call this
  for every member", and most of them would do better with "tell me what
  this type contains" (6.4).

---

## 5. Goals, non-goals and invariants

### 5.1 Invariants

1. **Wire format.** For every type the legacy backend accepts, all type
   hashes (`type_hash`, `static_type_hash`) and all serialized bytes are
   identical across backends and compilers. "Bytes" means bytes that carry
   data. Padding and unused container slots are covered by 8.3.
2. **C++17 support.** `cxx_std_17` stays the minimum. Newer backends are
   selected by feature-test macros.
3. **Single header.** `cista.h` keeps working in every mode.
4. **Newly accepted types.** A newer backend may accept a type that the
   legacy backend rejects. There are two kinds:
   - **Superset types:** the meaning is obvious and no member is left out
     (more than 128 members, empty bases, C-array members, all data in
     one base). These are
     accepted automatically. Their type hash is new wire format and is
     frozen at the first release that accepts them (decision 13.5).
   - **Extension types:** there is a real choice or a risk (bases with data,
     private members, bit-fields, anonymous members, skipped fields). These
     need an explicit opt-in on the type.
5. **No silent loss.** No backend may compile a type and leave out a member
   that the user did not explicitly exclude.
6. **Skipping is invisible.** Work that the engine skips must not change a
   single output byte, and must not accept a buffer that today's checks
   reject. Section 6.4 gives the argument for each analysis.
7. **Never slower.** No backend may be slower than today's code on any
   workload of the benchmark suite (10.6), at `-O2` and at `-O0`.
8. **`cista_members()` and user overloads always win.** A type with a custom
   `serialize`, `deserialize`, hook or `type_hash` is called exactly as
   today, and the engine assumes nothing about it (6.5).

### 5.2 Goals

- G1: no ladder and no tuples in the hot path on C++26 compilers; no
  128-member limit.
- G2: compile-time cost for wide structs down by at least 10× against
  legacy (measured: 11–19×), and the engine not slower to compile than the
  pack backend (measured: 26% faster at `-O2`).
- G3: run time. On the workloads of 3.12:
  - a verbatim payload costs one block copy to save and nothing to load;
  - no pointer bookkeeping when no non-owning pointer is reachable;
  - `WITH_VERSION` costs one 8-byte write, not a hash computation.
- G4: automatic member names for printing and diagnostics.
- G5: base classes, non-aggregates and non-default-constructible types
  without hand-written `cista_members()`.
- G6: per-field options through annotations.
- G7: deterministic output.
- G8: a schema hash that notices renamed and reordered members.

### 5.3 Non-goals

- Code injection (not in C++26).
- Changing the default wire format or hash algorithms.
- Removing `cista_members()` or the legacy backend.
- Reflection in CUDA device code.
- Rewriting the container serializers. Their semantics (offset fix-ups,
  self-allocation flags, control bytes) cannot be inferred by reflection.
  Each container only gains a declaration of what it contains (6.4).

---

## 6. Target architecture

### 6.1 Feature detection

New header `include/cista/reflection/backend.h`:

```cpp
#pragma once
#if defined(__has_include) && __has_include(<version>)
#  include <version>
#endif

// Reflection (P2996) + expansion statements (P1306): the primary backend.
#if !defined(CISTA_NO_REFLECTION) && !defined(__CUDACC__) &&                \
    defined(__cpp_impl_reflection) && defined(__cpp_expansion_statements)
#  include <meta>
#  if defined(__cpp_lib_reflection)
#    define CISTA_HAS_REFLECTION 1
#  endif
#endif
#if !defined(CISTA_HAS_REFLECTION)
#  define CISTA_HAS_REFLECTION 0
#endif

// Structured-binding packs (P1061): the fallback when reflection is off.
#if !defined(CISTA_NO_BINDING_PACKS) && defined(__cpp_structured_bindings) && \
    __cpp_structured_bindings >= 202411L
#  define CISTA_HAS_BINDING_PACKS 1
#else
#  define CISTA_HAS_BINDING_PACKS 0
#endif
```

- `CISTA_NO_REFLECTION` and `CISTA_NO_BINDING_PACKS` are escape hatches for
  compiler bugs. CI also uses them to test every backend on one compiler.
- No `__has_include(<meta>)` (2.2).

### 6.2 Layers

```
 ┌───────────────────────────────────────────────────────────────────────────┐
 │ L4  Consumers: serialization.h, hashing.h, equal_to.h, type_hash/*,       │
 │     printable.h, member_index.h                                           │
 ├───────────────────────────────────────────────────────────────────────────┤
 │ L3  Analyses (reflection engine)                                          │
 │     verbatim (save / load), pointer reachability, layout (padding,        │
 │     bitwise equality), compile-time hashes                                │
 ├───────────────────────────────────────────────────────────────────────────┤
 │ L2  Type model (reflection engine)                                        │
 │     classification, fields, bases, offsets, names, annotations,           │
 │     customisation detection; the only code that names std::meta           │
 ├───────────────────────────────────────────────────────────────────────────┤
 │ L1  Member access                                                         │
 │     cista_members() → reflection splices → packs → legacy ladder          │
 └───────────────────────────────────────────────────────────────────────────┘
```

Without reflection only L1 exists. L3 then answers with constants that are
always safe: nothing is verbatim, a pointer may be reachable. The consumers
are written once against L3 and compile in every backend. The advanced
prototype is built this way.

### 6.3 How a type is read

The engine classifies a type before it touches its members. First match
wins:

| # | Class | How it is handled | What the analyses know about it |
|---|---|---|---|
| 1 | Has a user overload (6.5) | The overload is called, as today | Nothing. Never skipped, may contain pointers. |
| 2 | Has `cista_members()` | Tuple path, as today | Nothing in the first version. Later: the element types of the tuple. |
| 3 | Cista container (`vector`, `string`, `hash_storage`, …) | Its own serializer, as today | A small declaration per container: element types, and whether it owns them (6.4). |
| 4 | Scalar, pointer, union, C array | Directly; arrays element by element | Everything. |
| 5 | Plain aggregate (today's `to_tuple_works_v` conditions) | Members through reflection splices, found with the structured-binding rule | Everything. |
| 6 | Extension type marked `[[=cista::attr::reflect]]` | Bases, then members, through splices (7.11) | Everything. |
| 7 | Anything else | `static_assert` that names the type and suggests 2 or 6 | – |

Arbitrary non-aggregates are never reflected automatically. Doing so would
"serialize" `std::string` or `std::vector` member by member as raw pointers.

This order is what makes reflection safe for existing types. Each pitfall
of a naive replacement (3.5) is handled by a row:

| Pitfall of naive reflection | Handled by |
|---|---|
| Base-class members silently dropped | Row 5 reads the members of the one class of the hierarchy that has data, as structured bindings do (3.5, in the prototype). Today's standard-layout condition already rejects data in two classes, and the engine asserts it as well. Bases next to derived-class data are read only in row 6. |
| C-array member does not compile | Row 4. In the prototype (3.11). |
| Top-level C array in `to_tuple` | `to_tuple` of an array keeps the structured-binding implementation (pack or ladder). Planned. |
| `std::array` seen as one member | Row 3 for members: `cista::array` is `std::array` and has its own overloads (works in the prototype). `to_tuple(std::array)` keeps the tuple protocol (planned). |
| Anonymous struct accepted | Rejected in row 5 (`has_identifier` is false), allowed only in row 6. Planned. |

When reflection is off, row 5 uses packs (GCC 16 in C++26 mode) or the
ladder (C++17), row 6 does not exist, and nothing else changes.

### 6.4 The analyses

Each analysis is a `consteval` function over the type model. Its result is
a constant per type (and per mode where it matters), stored in a variable
template, so it is computed once.

#### Verbatim when saving

*Definition.* `T` is verbatim for a context if the generic serializer would
write nothing but bytes that equal `T`'s memory.

- Integers: yes, unless the mode converts endianness and `sizeof(T) > 1`.
- Floating point, enums, unions: yes (today's code writes nothing for them).
- Raw pointers, `offset_ptr`, `indexed<T>`: no.
- C arrays and `array<T, N>`: if `T` is.
- Aggregates read by the engine: if every member is.
- Containers that own heap data, and classes 1 and 2: no.

*Use.* A parent skips its verbatim children. The generic struct loop skips
verbatim members; `vector`, `array`, `unique_ptr` and `hash_storage` skip
the element loop when the element type is verbatim. This generalises
`is_verbatim_integer_vector`, which upstream added for integer vectors in
`66d2685`.

*Why it is safe.* Skipping happens only at call sites that have just copied
the parent's block into the buffer (the root object, a vector's elements, a
`unique_ptr` target, hash-map entries) or that sit inside such a block
(members, array elements). The bytes are already there. A direct call
`serialize(c, &x, pos)` from user code still writes.

*Open point: `bool`.* The engine treats `bool` like any one-byte integer.
Upstream's integer-vector shortcut excludes it. The written byte is the
same either way for a valid `bool`. See decision 13.4.

#### Verbatim when loading

*Definition.* `T` is verbatim for a context if `deserialize` would convert
nothing, check nothing and visit nothing below it: no pointers, no
containers, no endian conversion.

*Use.* The generic struct loop skips verbatim members. A `vector` or
`array` with a verbatim element type skips its element loop.

*Why it is safe.* The only work today's code does for such a child is
`check_ptr(child)`: a bounds and alignment check of an object that lies
inside a parent that was already checked. A struct's check covers
`sizeof(T)` bytes at the struct's alignment, so it covers every member. A
vector's `check_state` checks the whole element buffer and its alignment.
The engine skips only in these three places (struct members, vector
elements, array elements). The root object is always checked.

#### Pointer reachability

*Question.* Starting from the root type, can serialization reach a
non-owning pointer (a raw pointer or `offset_ptr` member)?

*Why it matters.* `serialization_context::offsets_` maps addresses to
buffer positions. Only `resolve_pointer` reads it, and only non-owning
pointers call `resolve_pointer`. Today every `unique_ptr` target and every
`indexed` object is inserted anyway.

*Method.* A depth-first walk over the type graph with a visited list:

- raw pointer or `offset_ptr`: yes;
- scalar, union, string: no;
- `vector`, `unique_ptr`, `hash_storage`, `array`, `indexed`: look at the
  element type;
- aggregate read by the engine: look at every member;
- anything with a user overload, `cista_members()`, or a container the
  walk does not know: yes (conservative).

The visited list makes cycles terminate
(`node` → `vector<unique_ptr<node>>` → `node`).

*Use.* The top-level `serialize` passes the result to the context as a
template argument (`TRACK_POINTERS`). When it is false, the insertions into
`offsets_` and `vector_ranges_` are not compiled.

*Why it is safe.* If no code path can call `resolve_pointer`, nobody reads
the maps. "Unknown" always means "track".

#### Layout

A flat list of leaf subobjects (offset, size, kind), through nested
structs, bases and arrays (3.15). Derived facts:

- **Padding ranges** for `mode::ZERO_PADDING` (8.3).
- **Bitwise equality:** no padding and only integer or enum leaves. Used by
  `equal_to` (7.3).
- **Layout facts for the schema hash** (8.2).

#### Compile-time hashes

`type_hash_v<T>` (3.14) and the existing `static_type_hash`, both computed
from the type model without instances.

### 6.5 Detecting user overloads

The analyses are only sound if the engine knows that the generic code
handles a type. Cista has **four** overloadable entry points for
(de)serialization and one for hashing:

| Function | Overloaded by |
|---|---|
| `serialize(Ctx&, T const*, offset_t)` | every container, user types |
| `deserialize(Ctx const&, T*)` | user types (`test/std_vector_test.cc`), `rtree` |
| `convert_endian_and_ptr`, `check_state`, `recurse` | every container, user types |
| `type_hash(T const&, hash_t, std::map&)` | every container, user types |

The prototype makes each generic function return an empty tag type instead
of `void`, and asks the compiler which overload it would pick:

```cpp
namespace detail { struct generic_tag {}; }

template <typename Ctx, typename T>
detail::generic_tag serialize(Ctx&, T const*, offset_t);   // was: void

template <typename Ctx, typename T>
inline constexpr bool is_generic_serialize_v =
    std::is_same_v<decltype(serialize(std::declval<Ctx&>(),
                                      std::declval<T const*>(), offset_t{})),
                   detail::generic_tag>;
```

A type is "handled generically" only if the probe says so for every entry
point that the analysis depends on.

Consequences:

- Callers that ignore the result are unaffected. That is every call in
  Cista and in its tests.
- A user who forward-declares the generic function with `void` gets an
  ambiguity error. Cista's own `containers/rtree.h` did exactly that and
  had to be changed.
- Like every overload-based design, the probe sees only the overloads that
  are declared before the first use. Cista already has this rule for the
  overloads themselves.

Alternatives, if the return-type change is not acceptable (decision 13.2):
an explicit opt-out trait that custom types must specialise (safe only if
users remember it), or keeping the engine's skipping off for any type that
is not on a list of known-generic kinds (safe, but user aggregates would
need to be probed some other way).

### 6.6 Core code

Member list (works around the GCC bug of 3.6):

```cpp
template <typename T> consteval auto make_fields() {
  auto const v = std::meta::nonstatic_data_members_of(
      data_class(^^T), std::meta::access_context::unchecked());   // 3.5
  std::array<std::meta::info, field_count<T>()> a{};
  if constexpr (a.size() != 0U) {                        // 3.7.2
    for (std::size_t i = 0; i != a.size(); ++i) a[i] = v[i];
  }
  return a;
}
template <typename T> inline constexpr auto fields_v = make_fields<T>();
```

The generic struct serializer (from the prototype):

```cpp
template for (constexpr auto m : detail::reflected_fields_v<Type>) {
  if constexpr (!detail::ser_verbatim_v<Ctx, typename[:std::meta::type_of(m):]>) {
    constexpr auto off = static_cast<offset_t>(std::meta::offset_of(m).bytes);
    serialize(c, &(origin->[:m:]), pos + off);
  }
}
```

The verbatim analysis for an aggregate:

```cpp
auto r = true;
template for (constexpr auto m : reflected_fields_v<T>) {
  r = r && ser_verbatim_v<Ctx, typename[:std::meta::type_of(m):]>;
}
return r;
```

The reachability walk works on `std::meta::info` values, not on templates,
which is what makes the visited list possible (shortened from the
prototype):

```cpp
consteval bool may_reach_raw_ptr(std::meta::info ctx, std::meta::info t,
                                 std::vector<std::meta::info>& seen) {
  using namespace std::meta;
  t = remove_cv(dealias(t));
  if (std::ranges::contains(seen, t)) return false;
  seen.push_back(t);
  if (is_pointer_type(t)) return true;
  if (is_scalar_type(t) || is_union_type(t)) return false;
  if (has_template_arguments(t)) {
    auto const tmpl = template_of(t);
    if (tmpl == ^^offset_ptr) return true;
    if (tmpl == ^^basic_vector || tmpl == ^^basic_unique_ptr /* … */)
      return may_reach_raw_ptr(ctx, template_arguments_of(t)[0], seen);
  }
  if (!extract<bool>(substitute(^^is_generic_serialize_v, {ctx, t})))
    return true;                                          // user overload
  for (auto const m : nonstatic_data_members_of(data_class(t),
                                                 access_context::unchecked()))
    if (may_reach_raw_ptr(ctx, type_of(m), seen)) return true;
  return false;
}
```

Fallback member access for the pack backend (unchanged from revision 2,
verified on GCC and Clang):

```cpp
template <typename T, typename Fn>
void for_each_ptr_field(T& t, Fn&& fn) {
  auto& [... p] = t;
  auto const call = [&](auto* ptr) { fn(ptr); };   // callbacks take auto&
  (call(&p), ...);
}
```

### 6.7 Mixing backends in one program

Two translation units built with different backends both instantiate
`cista::serialize<Ctx, T>` with the same name and different bodies.
Formally this breaks the one-definition rule. In practice the linker keeps
one copy, and both copies produce the same bytes (invariant 1, verified
between the engine and the C++17 build in 3.12). Cista already has this
situation between C++17 and C++20 builds (`strong.h` and `variant.h`
contain `#if __cplusplus >= 202002L`).

One new point: the serialization context gets a third template argument
(`TRACK_POINTERS`). Functions that take the context are therefore different
instantiations in engine builds, which removes most of the name clashes.

The plan accepts the rest and documents it. A test links two such
translation units and compares their results (10.3).

---

## 7. Component-by-component plan

### 7.1 `arity.h`, `to_tuple.h`, `to_tuple_generator`

- `to_tuple` stays public API and keeps returning a tuple of references.
  Phase 1 adds the reflection and pack overloads (prototype exists).
- `arity<T>()` keeps its legacy meaning (number of initialisers), because
  the portability check of decision 13.5 uses it.
- The ladder and the generator stay for C++17. Newer backends exclude the
  ladder with the preprocessor.

### 7.2 `for_each_field`, `for_each_ptr_field`

- Phase 1: tuple-free versions for reflection and packs (verified).
- They remain the public iteration API. Cista's own generic serializer
  stops using them in engine builds and loops over the members directly
  (6.6), because the callback costs instructions (3.12).
- The `cista_members()` path keeps using the tuple.
- Phase 1 (reflection): `for_each_field_named(t, fn(name, value))`.

### 7.3 `equal_to.h`

- Phase 1: compare members directly, without building two tuples. Not
  prototyped yet.
- Phase 2: one `memcmp` when the layout analysis proves bitwise equality
  and no member type has a user `operator==` (3.15).

### 7.4 `static_type_hash.h`

- Phase 1: take the member types from the type model instead of
  `decltype(to_tuple(T{}))`. No tuple, no `T{}`. For the pack backend the
  same list comes from a function template that opens the pack inside
  `decltype`. Not prototyped yet.
- The hash algorithm and the order of `combine` calls must not change. The
  golden corpus guards this.

### 7.5 `type_hash.h`

- Phase 2: `type_hash_v<T>`, the compile-time form (3.14). `type_hash<T>()`
  returns it when it exists.
- A compile-time rule per container template, next to its run-time
  overload. A golden test compares the two for every container.
- Fallback when the type graph contains a user `type_hash` overload:
  today's run-time function, cached in a function-local `static`. This
  also fixes the per-call cost for C++17 users.
- Types that are not default-constructible work in the compile-time form.
- `type_hash` and `static_type_hash` already give different values for the
  same type. Each stays stable on its own.

### 7.6 `type_name.h`

- Phase 1: `cista::refl::qualified_name<T>()` built from `identifier_of`,
  `parent_of` and `template_arguments_of`, for diagnostics, printing and
  the schema hash v2 (8.2).
- It does **not** replace `type_str`/`canonical_type_str` in the existing
  hashes. Names enter those hashes for floats, enums, `chrono` periods and
  clocks, and `strong` tags. Template arguments that are values
  (`ratio<1,1000>`) are spelled by the compiler. Proving equality for all
  of that is not worth the risk.
- `canonical_type_str` becomes `constexpr` where `std::string` is (needed
  by 7.5; done in the prototype).

### 7.7 `hashing.h`

- Phase 1: automatic through tuple-free iteration. Verified (3.3).
- Not a target for bulk hashing. Hash values of keys decide the slot of an
  entry in a serialized hash map, so the function must not change.

### 7.8 `member_index.h`, `printable.h`, `comparable.h`

- Phase 1 (reflection): `member_index` as a `consteval` function with the
  member pointer as a template argument. The runtime overload stays.
- Phase 1 (reflection): `CISTA_PRINTABLE(cls)` without a name list uses
  `identifier_of`. The form with names keeps working and wins. Add a
  non-macro `cista::print`.
- Enum values printed by name (`enumerators_of`) change output, so they
  need an opt-in.
- `comparable.h`: no change. Document C++20 `operator<=>(…) = default` as
  the preferred way.

### 7.9 `cista_member_offset.h`

- No mechanical replacement. 10 of 37 uses in `serialization.h` name nested
  members (`cista_member_offset(Type, h_.ptr_)`), which `offsetof` supports
  and `^^Type::h_.ptr_` does not.
- All Cista containers are standard-layout, so they use the well-defined
  `offsetof` branch today. They keep it.
- The generic struct loop uses `std::meta::offset_of` (6.6). This does not
  change optimised code (3.12).

### 7.10 `serialization.h`

This file carries most of the engine work.

- Phase 1: the generic `serialize` and `deserialize` loop over members
  directly in engine builds.
- Phase 2: customisation detection (6.5); verbatim skipping in the generic
  code and in every container that has an element loop (`vector`,
  `array`, `unique_ptr`, `hash_storage`, `optional`, `variant`, `tuple`,
  `pair`, the multimaps, `nvec`, `vecvec`); `TRACK_POINTERS` in the
  context; the compile-time version hash.
- The prototype covers the generic code, `vector`, `array`, `unique_ptr`
  and `hash_storage` when saving, and the generic code, `vector` and
  `array` when loading. The other containers are conservative: they never
  skip.
- Phase 3: extension types (7.11).
- Phase 4: padding (8.3), annotations (8.1).
- The overload-based customisation points stay. They are public API.

### 7.11 Extension types (reflection only)

A type marked `[[=cista::attr::reflect]]` is read with splices. Rules:

- **Bases with data.** Each direct base is treated as a leading nested
  subobject, in declaration order (`bases_of`, `t.[:base:]`). This is what
  the documented `cista_members()` pattern does
  (`std::tie(*static_cast<parent*>(this), z_)` in
  `test/inherited_derived_test.cc`). A user who switches from that pattern
  to the annotation should get the same type hash. A golden test must prove
  it.
- **Private members** are included (`access_context::unchecked()`).
- **Rejected with a `static_assert`:** polymorphic types, virtual bases,
  reference members (`is_reference_type(type_of(m))`, needed because these
  types skip the standard-layout gate), unions with pointers or containers.
- **Anonymous struct members:** treated as a nested struct. Anonymous union
  members: copied raw, like named unions.
- **Bit-fields:** see 8.6.
- All analyses of 6.4 apply to extension types without extra work, because
  they run on the type model.

### 7.12 Containers

- No rewrite. `bitset`, `bitvec`, `nvec` and `pair` keep `cista_members()`.
- Each container template gets three small declarations for the engine:
  what its element types are and whether it owns them (for reachability),
  whether its element loop may be skipped (for verbatim), and its
  compile-time type-hash rule (7.5).
- `variant`: the overload of `convert_endian_and_ptr` has a template
  parameter that cannot be deduced, so it is never called (3.8). Fix it
  while adding the declarations.

### 7.13 Single header and GPU

- `tools/uniter`: `backend.h` must come first. The generated `cista.h` was
  verified with the member-access prototype (reflection on GCC, packs on
  Clang). It still has to be rebuilt with the advanced patch.
- `__CUDACC__` disables reflection (6.1). Packs depend on the host compiler
  in C++26 mode and are detected by the macro.

### 7.14 Targets (`buf`, `file`)

Not reflection, but next on the profile once the engine is in (3.12):

- `buf::write(ptr, size, alignment)` grows the vector with `resize`, which
  zero-fills the new bytes, and then copies over them. An append that does
  not zero-fill needs a different growth call or buffer type.
- Each positional `write(pos, value)` checks bounds. Writes into a block
  that the context has just appended cannot be out of bounds. An unchecked
  internal path is possible, but it changes the target interface, which
  users implement.

Both are listed for measurement in Phase 2. Neither was measured.

---

## 8. New capabilities

Each item says which backends can have it. All of them build on the type
model of the engine (6.2).

### 8.1 Annotations (reflection only)

```cpp
namespace cista::attr {           // only defined when CISTA_HAS_REFLECTION
struct reflect_t {};  inline constexpr reflect_t reflect{};   // extension type (7.11)
struct skip_t {};     inline constexpr skip_t skip{};         // member is not serialized
struct since { std::uint32_t version; };                       // schema evolution (8.5)
struct strict_enum_t {}; inline constexpr strict_enum_t strict_enum{};  // 8.7
}
```

Rules that follow from how annotations compile:

- `[[=x]]` is a syntax error on Clang and MSVC. On GCC in C++17 mode it is
  accepted with a warning and ignored. So a type that uses annotations can
  only be built where reflection is on.
- The annotation types are only defined when `CISTA_HAS_REFLECTION` is 1.
  Then GCC without `-freflection` fails with "undeclared identifier" instead
  of ignoring the annotation.
- Cista provides **no macro** that expands to nothing on other compilers for
  annotations that change the wire format (`skip`, `since`, `reflect`). Such
  a macro would make two builds of the same type disagree.
- `skip` must be defined exactly, because Cista copies whole objects: the
  member's bytes are written as zero, its value is left out of `hashing` and
  equality, and loading rejects a buffer in which it is not zero. The type hash
  covers the place it takes, not its name or type. Its type must tolerate being
  all zero.

### 8.2 Schema hash v2 (reflection only)

Today's type hash ignores member names. Renaming a member, or swapping two
members of the same type, keeps the hash, and old data is then read into the
wrong members without an error.

- New mode bit `mode::WITH_SCHEMA_HASH = 1U << 9` (bits 0–8, 29 and 30 are
  taken).
- Computed at compile time from qualified type names (7.6), member names,
  offsets, sizes, alignments, `sizeof(offset_t)` and container tags.
- Separate from `WITH_VERSION` and `WITH_STATIC_VERSION`, and exclusive with
  them. Existing buffers are not affected.
- Because it needs member names, C++17 builds cannot produce or check it.
  A buffer written with this mode can only be read by reflection builds, or
  with `SKIP_VERSION`. This must be documented clearly.

### 8.3 Deterministic output (all backends)

Bytes that carry no data reach the buffer in three ways:

1. padding inside the root object and nested structs;
2. padding inside elements of vectors and other heap blocks;
3. unused parts of containers: the bytes after `self_allocated_`, the unused
   part of a short-string buffer, empty hash-map slots.

`CISTA_ZERO_OUT` exists today and covers `variant` and `hash_storage`
allocations only.

Plan: a mode `mode::ZERO_PADDING`.

- With reflection the gaps are compile-time constants, through nested
  structs, bases and arrays (verified, 3.15).
- Legacy and pack backends compute the gaps at run time from member
  addresses and sizes.
- Elements in heap blocks cost one pass per container. That is why this is a
  mode and not the default.
- Old readers read such buffers correctly. Only the bytes of padding change.
- It also stops stack and heap bytes from leaking into files.

### 8.4 Fix-up pruning

Revision 2 listed this as a feature for loading. It is now the verbatim
analysis of the engine and applies to saving and loading (6.4, measured in
3.12).

### 8.5 Schema evolution (reflection only, research)

`[[=since{N}]]` plus `define_aggregate` can generate the layout that a
version-N writer used. Verified on a small case: a struct without its
`since{2}` members was generated at compile time. A generated `migrate`
function would copy members by name. Together with 8.2, the stored hash
could select the right old layout. Nested containers need recursive
migration. This is a prototype item, not a commitment.

### 8.6 Bit-fields (reflection only)

`std::tie` cannot bind bit-fields, so every backend rejects them today.
`is_bit_field`, `bit_size_of` and `offset_of(m).bits` work (verified).
Possible support: raw copy, widths in the type hash, and a `static_assert`
under `SERIALIZE_BIG_ENDIAN`, because bit-field order depends on the ABI.

### 8.7 Enum validation (reflection only)

With `[[=strict_enum]]`, `check_state` verifies on load that the value is
one of `enumerators_of`. Flag enums need a variant that checks the bits.

### 8.8 Better diagnostics (reflection only)

With P2741, a `static_assert` can name the member path that has no
serializer (`graph::nodes[]::edges[]::foo`).

---

## 9. Build system, CI and tooling

| Item | Change |
|---|---|
| Pin the standard | Every test target sets an explicit C++ standard. Compiler defaults differ (GCC 16: C++20), see 3.8. |
| New test target | `cista-test-26` next to `cista-test-23`. CMake needs ≥ 3.25 for `cxx_std_26`; guard with a version check and keep the library target at `cxx_std_17`. |
| CMake options | `CISTA_BINDING_PACKS` and `CISTA_REFLECTION`, each `AUTO` / `ON` / `OFF`. `OFF` defines the `CISTA_NO_…` macro. `ON` fails at configure time if a `check_cxx_source_compiles` probe fails. |
| `-freflection` | Needed on GCC. Add it to test targets only, never to the `INTERFACE` target. Document it. |
| CI: packs | Add one GCC 16 job with `-std=c++26` and no `-freflection`. |
| CI: reflection | Add GCC 16 with `-std=c++26 -freflection`, Release and Debug with valgrind. This is the primary configuration. |
| CI: benchmarks | A job that builds the benchmarks of 10.5 and 10.6 and records instruction counts (`perf stat`), compile time and code size per backend. Instruction counts are stable enough to gate on; wall time is not (3.12). |
| CI: legacy on GCC 16 | GCC 16 with `-std=c++17`, and with `-std=c++26 -DCISTA_NO_BINDING_PACKS -DCISTA_NO_REFLECTION`. |
| CI: existing jobs | The Clang and MSVC jobs that exist today keep testing the legacy backend. They are not extended. |
| Golden job | Section 10.2. |
| Fuzzers | The fuzz targets use libFuzzer, which needs Clang, so the engine cannot be fuzzed that way. Replay the saved corpora with the GCC reflection build (`-DMAIN` targets) and require the same accept/reject result as the legacy build for every input. For new inputs, a GCC-based fuzzer such as AFL++ with its GCC plugin can drive the same `-DMAIN` targets. This was not tried. |
| clang-format | Check that clang-format-22 handles the new syntax. 23.1.2 does (3.10). |
| clang-tidy | Cannot parse reflection code. Reflection code sits behind `#if CISTA_HAS_REFLECTION`, which clang-tidy sees as false. |
| Warnings | Clang 23 `-Weverything` needs `-Wno-lifetime-safety-*` or fixes in `test/bitvec_test.cc` before the existing Clang job moves to it. Not part of this work. |
| Packaging | The single-header release artifact stays one file. Package recipes (Conan, vcpkg) were not examined. |

---

## 10. Testing and verification strategy

### 10.1 Run everything on every backend

The existing tests run on GCC 16 in four configurations: C++17 legacy, C++26
legacy, C++26 packs, and the C++26 reflection engine, the last one with and
without the compile-time type hash. The CI jobs that exist today (GCC 15,
Clang 22, MSVC, all legacy) keep running unchanged.

### 10.2 Golden compatibility corpus

This is the safety net for invariant 1. It must exist before any library
code changes.

- A fixture defines about 100 representative types:
  - every container;
  - nested structs and `ptr` cycles;
  - `variant`, `optional`, `strong`, `chrono`;
  - enums (scoped, unscoped, in anonymous namespaces, nested in templates);
  - floats;
  - `cista_members` types, including the inheritance pattern;
  - empty structs;
  - the `offset` and `raw` namespaces.
- **Committed type hashes.** `golden/hashes.txt` holds `type_hash`,
  `static_type_hash` and `canonical_type_str` for every type, generated once
  with the current release in C++17. Every backend must print the same file.
- **Committed buffers.** `golden/*.bin` holds buffers written by the current
  release in every mode combination. Every backend must deserialize them
  with all checks on and compare equal to the in-code fixture values.
- **Byte identity.** On one machine, each backend serializes the fixture
  from zeroed storage with `CISTA_ZERO_OUT` and the outputs are compared
  byte for byte.
- **Engine on and off.** The reflection build serializes the fixture once
  normally and once with every analysis forced to its conservative answer.
  The buffers must be identical. This is the direct test of invariant 6.
- **Type hash, both forms.** `type_hash_v<T> == type_hash<T>()` for every
  fixture type and every container template.
- Separate files where sizes differ (32-bit `offset_t`, big endian).

### 10.3 Behaviour tests

- The table in 3.5 becomes a test: each row is either a round-trip test or a
  compile-fail test (CMake `try_compile` harness).
- Superset types (200 members, empty base, C-array member,
  `struct D : B {}`) round-trip and have pinned hashes.
- Customisation detection: a struct of plain integers with a user overload
  of `serialize`, `deserialize`, `convert_endian_and_ptr`, `check_state` or
  `recurse` must still have that overload called. One test per entry point.
- Pointer reachability: types with and without non-owning pointers, cyclic
  type graphs, a pointer in a base class, a pointer behind a user overload.
  Each result is compared with the buffer written with tracking forced on.
- Extension types: a `[[=reflect]]` type with a base has the same hash as
  the `cista_members()` pattern.
- Two translation units with different backends linked into one test (6.7).
- Annotations, including a malformed buffer that `strict_enum` must reject.
  Add it to the fuzz corpus.

### 10.4 Compiler-bug regression tests

One test per workaround: the 3.6 repro (written so that it passes with the
workaround), empty structs, captured reflection values.

### 10.5 Compile-time benchmark

`tools/bench/wide_structs.py` generates the benchmarks of 3.3 and 3.13. CI
records CPU time, peak memory and code size per backend and per operation.
**The script must check the compiler's exit code** (3.7.5).

### 10.6 Run-time benchmark

`tools/bench/runtime.cc` holds the workloads of 3.12 and a few more (hash
maps, strings only, deep nesting, raw pointers, big endian). For each
workload it reports wall time, instructions per operation and a hash of
the output. CI compares the output hash across backends and gates on the
instruction counts: no backend above the committed baseline (invariant 7),
and the engine at or below its committed targets (G3).

---

## 11. Phased roadmap

Each phase has an exit condition. Tests and review are part of every phase.

### Phase 0: Infrastructure

- Golden corpus generated from the current release (10.2).
- `backend.h`, CMake options, `cista-test-26`, pinned standards.
- New CI jobs, GCC 16 only (section 9). Fix the `zip` guard (3.8).
- Run-time and compile-time benchmark harness with instruction counts
  (10.5, 10.6), recorded for the current release as the baseline.
- Report the GCC bug (3.6).

**Exit:** green CI with no library change; golden files and baseline
numbers committed.

### Phase 1: Reflection core

- Member access without tuples: `to_tuple`, `for_each_field`,
  `for_each_ptr_field` for reflection and for packs (prototype exists).
- The type model (L2 of 6.2): classification (6.3), member list with the
  structured-binding rule for bases, offsets, names. All `std::meta` calls
  live here.
- Direct member loops in the generic `serialize` and `deserialize`.
- Tuple-free `equal_to` and `static_type_hash` member list.
- `field_names<T>()`, `for_each_field_named`, `qualified_name<T>()`,
  `CISTA_PRINTABLE(cls)` with automatic names, `consteval member_index`.
- Decide and pin the hashes of superset types (13.5).

**Exit:**

- all tests and the golden corpus pass on every backend;
- the 3.5 table is a test, including `struct D : B {}`;
- compile time for wide structs at least 10× better than legacy with packs
  and with reflection at `-O0`;
- no workload slower than the baseline.

### Phase 2: Optimisation engine

- Customisation detection for all entry points (6.5), after decision 13.2.
- Verbatim analysis and skipping in the generic code and in every
  container with an element loop (7.10, 7.12).
- Pointer reachability and `TRACK_POINTERS`.
- Compile-time `type_hash_v` with a rule per container, the cached
  run-time fallback, and its use in `WITH_VERSION` and `DEEP_CHECK`.
- Layout model; bitwise `equal_to`.
- Measure the two target-side items of 7.14 and decide.

**Exit:**

- byte identity between the engine and `CISTA_NO_REFLECTION` on the whole
  corpus;
- the goals of G3 met on the benchmark, with instruction counts gated in
  CI;
- one test per customisation point proving that a user overload is still
  called;
- compile time not worse than the pack backend.

### Phase 3: Extension types

- `[[=cista::attr::reflect]]`: bases with data, private members, anonymous
  struct members (7.11). The analyses apply automatically.
- Types that are not default-constructible in both type hashes.
- Bit-fields (8.6), if wanted.

**Exit:** hash equality with the `cista_members()` pattern proven by test;
compile-fail tests for every rejected case.

### Phase 4: Serialization features

- `mode::ZERO_PADDING` from the layout model, with a run-time version for
  the other backends.
- Annotations `skip`, `since`, `strict_enum`.
- Schema hash v2.
- Schema evolution prototype.

**Exit:** each feature documented, fuzzed with malformed buffers, and
tested on every backend that supports it.

### Phase 5: Release and documentation

- README: feature and performance table per backend (C++17 / C++26 packs /
  C++26 reflection), and a clear statement that the C++26 backends are
  supported on GCC only. Migration notes, including the return type of the
  generic functions (6.5).
- Version 0.8. Nothing is removed.

### Dependencies

```
Phase 0 ──► Phase 1 ──► Phase 2 ──► Phase 3 ──► Phase 5
                           │           │
                           └──► Phase 4 ◄
   (padding needs the layout model of Phase 2; annotations and schema hash need Phase 3)
```

---

## 12. Risk register

| Risk | Likelihood | Impact | Mitigation |
|---|---|---|---|
| A change alters a type hash or a buffer | Medium | **Critical** | Golden corpus first (Phase 0); byte identity between engine on and off in CI |
| The engine skips work for a type that has a user overload | Medium | **Critical** (crash or corrupt data, seen once in 3.7) | Probe every entry point (6.5); one test per entry point; "unknown" always means "do the work" |
| An analysis is wrong for a container (says verbatim or pointer-free when it is not) | Medium | High | Containers are opaque until they get an explicit declaration (7.12); corpus compared with skipping forced off |
| A backend silently drops members | Happened in the prototypes (3.5) | High | Classification before reading (6.3); invariant 5; the 3.5 table as tests |
| The tag return type breaks user code that re-declares a generic function | Low | Medium (compile error, easy to fix) | Release note; decision 13.2 |
| Skipping hides a check that today rejects a bad buffer | Low | High | Argument per analysis (6.4); fuzzers run with the engine on and off and must agree on accept/reject |
| Superset types get a hash that is later regretted | Medium | High (frozen wire format) | Decide explicitly before the first release (13.5); pinned-hash tests |
| A type compiles with the engine but not with the legacy backend on another compiler | Certain for superset and extension types | Medium | Feature table in the README; optional portability check (13.5) |
| GCC 16 reflection bugs beyond 3.6 | High | Medium to high: there is no second compiler to move to | `CISTA_NO_REFLECTION` falls back to packs; a regression test per workaround; report bugs upstream early |
| The engine is tested on one compiler only | Certain, accepted with the GCC-only decision | Medium | All `std::meta` use in one layer, so a second compiler can be added later; nothing in the engine may rely on GCC-specific behaviour without a comment |
| A wrong result is a GCC bug, not a Cista bug, and nobody can tell | Low | High | Byte identity against the legacy build on the whole corpus (10.2) catches it either way |
| Annotated types ignored on a non-reflection build | Medium | High | Annotation types only defined with reflection; no empty macros (8.1) |
| API spelling drift in `std::meta` | Medium | Low | One wrapper layer |
| Mixed backends in one binary | Certain | Low | Same bytes by invariant 1; link test (6.7) |
| A benchmark reports a success that was a failed compile, or a ratio that is mostly noise | Both happened (3.7.5, 3.12) | Medium | Scripts check exit codes; gate on instruction counts, not on wall time |
| Users on Clang or MSVC get none of the new work | Certain, accepted with the GCC-only decision | Low to medium | The legacy backend is untouched for them; the README says so; revisit when another compiler ships reflection |

---

## 13. Open decisions for the maintainers

1. **Pack backend.** *Decided: the new work targets GCC only for now.*
   What is left to decide is whether to keep the pack backend at all. Its
   remaining role is the fallback on GCC 16 when reflection is off: wide
   structs then still compile in 5–8 s instead of 66–76 s (3.13). It costs
   about 30 lines, which are written and tested, and one CI job. The plan
   recommends keeping it as the escape hatch for GCC reflection bugs.
   Dropping it gives a two-backend design (legacy and reflection).
2. **Detecting user overloads.** Is it acceptable that the generic
   `serialize`, `deserialize`, `convert_endian_and_ptr`, `check_state`,
   `recurse` (and later `type_hash`) return a tag type instead of `void`?
   It is source-compatible unless user code re-declares one of them. The
   plan recommends yes. The alternatives are weaker (6.5).
3. **Engine features without reflection.** *Closed with the GCC-only
   decision.* The analyses are built once, with reflection. On GCC, anyone
   who can use packs can turn reflection on. One exception costs nothing
   and helps every user: caching the run-time type hash in a `static`
   (7.5).
4. **`bool` and verbatim.** Treat `bool` as verbatim (the engine's current
   behaviour), or exclude it like upstream's integer-vector shortcut does?
   Excluding it means any struct with a `bool` member is not skipped.
   The plan recommends treating it as verbatim, and asking the author of
   `66d2685` why it was excluded there.
5. **Superset types.** Accept types with more than 128 members, empty bases,
   C-array members and `struct D : B {}` automatically? Their hashes
   become wire format. The plan recommends yes, with pinned hashes, plus an
   optional `CISTA_PORTABLE` switch that asserts that the legacy backend
   would accept the type too. With GCC only, the switch matters for code
   that must also build as C++17.
6. **Compile-time type hash by default.** Use `type_hash_v` for
   `WITH_VERSION` as soon as every container has a rule, or keep it opt-in
   for one release? The plan recommends default-on after the golden test of
   7.5 passes.
7. **Bases with data.** Only through `[[=reflect]]` (plan's
   recommendation), or by default?
8. **Padding zeroing.** Mode only, or default in 0.8 with a release note?
9. **Reflection-only features.** Is it acceptable that names, annotations,
   schema hash v2 and the engine's speed only exist on reflection builds?
   The plan recommends yes, with clear `static_assert` messages elsewhere.
10. **Schema hash v2 contents.** Include member names? Then a rename is a
    breaking change, which is the point. Possibly offer a strict and a
    structural variant.
11. **Legacy generator.** Freeze at 128 members, or raise the limit for
    C++17 users?
12. **Bit-fields.** Worth supporting at all?

---

## 14. Appendices

### Appendix A: Prototypes

Both patches apply to `1d45f71`. Use one or the other, not both.

[`cpp26-reflection-prototype.patch`](cpp26-reflection-prototype.patch)
(141 lines) is member access only:

- `include/cista/reflection/to_tuple.h`: a reflection overload and a pack
  overload of `to_tuple`, selected by feature-test macros. The reflection
  member list follows the structured-binding rule for bases (3.5). The
  legacy overload is unchanged.
- `include/cista/reflection/for_each_field.h`: tuple-free branches for
  `for_each_field` and `for_each_ptr_field` in both new backends.

With this patch alone, a struct with a C-array member can be saved but not
loaded (3.5).

[`cpp26-reflection-advanced-prototype.patch`](cpp26-reflection-advanced-prototype.patch)
(958 lines) contains the first patch and adds the engine (3.11):

- `include/cista/serialization.h`: tag return types and probes, verbatim
  analysis for saving and loading, direct member loops, the reachability
  walk and `TRACK_POINTERS`, skipping in `vector`, `array`, `unique_ptr`
  and `hash_storage`, C-array members.
- `include/cista/type_hash/type_hash.h`: `type_hash_v<T>` with rules for 15
  class templates.
- `include/cista/type_hash/type_name.h`: `constexpr` canonical names where
  `std::string` allows it.
- `include/cista/containers/rtree.h`: the forward declaration of the
  generic `serialize` follows the new return type.

Notes:

- The analyses are behind `__cpp_impl_reflection`. The tag return types
  and the C-array branches are in every build. The suite passes with the
  patch in all five configurations of 3.11.
- Measurement switches, not proposed options: `CISTA_TUPLE_PTR_FIELDS`,
  `CISTA_NO_VERBATIM`, `CISTA_NO_PTR_ELISION`, `CISTA_CACHED_TYPE_HASH`.
  `CISTA_CT_TYPE_HASH` turns the compile-time hash on for `WITH_VERSION`.
- Prototype shortcuts that Phase 2 must replace: the list of known
  containers is written into the reachability walk; a container without a
  type-hash rule is not rejected (3.7.8); `type_hash` itself is not probed
  for user overloads; `cista_members()` types are opaque.
- Not in either patch: `backend.h`, the layout model (3.15), `equal_to`,
  `static_type_hash`, CMake and CI changes.

### Appendix B: `std::meta` in libstdc++ 16.2

Names found in `<meta>`: `nonstatic_data_members_of`,
`static_data_members_of`, `bases_of`, `members_of`, `enumerators_of`,
`annotations_of`, `annotations_of_with_type`, `identifier_of`,
`u8identifier_of`, `display_string_of`, `symbol_of`, `has_identifier`,
`offset_of`, `size_of`, `alignment_of`, `bit_size_of`, `type_of`,
`parent_of`, `has_parent`, `dealias`, `template_of`, `template_arguments_of`,
`substitute`, `define_aggregate`, `data_member_spec`, `reflect_constant`,
`reflect_constant_array`, `define_static_array`, `define_static_string`,
`extract`, `is_aggregate_type`, `is_trivially_copyable_type`,
`is_implicit_lifetime_type`, `is_bit_field`, `is_virtual`, `is_public`,
`is_enumerable_type`, `source_location_of`, `current_function`,
`has_default_member_initializer`, `variable_of`, `parameters_of`,
`access_context`, `exception`.

Checked by running code:

- `template for` over a `constexpr std::array` of reflections;
- base splicing `t.[:base:]`;
- `access_context::unchecked()` reaching private members;
- annotations on a class template seen through its specialisations;
- `define_aggregate` inside a `consteval { }` block;
- `offset_of(m).bits` and `bit_size_of` on bit-fields;
- `offset_of(^^Type::member)` with a dependent `Type`;
- `template_of` / `template_arguments_of` compared against `^^basic_vector`
  and other templates, through alias templates (`dealias`);
- `extract<bool>(substitute(^^variable_template, {…}))` to evaluate a
  variable template for a type that is only known as a reflection;
- `bases_of` + `offset_of` on a base to flatten a layout;
- `typename[:type_of(m):]` as a template argument inside `template for`.

### Appendix C: How to reproduce

```bash
git apply docs/cpp26-reflection-advanced-prototype.patch

# reflection engine (GCC >= 16)
cmake -G Ninja -S . -B build-refl -DCISTA_FMT=OFF -DCMAKE_BUILD_TYPE=Release \
      -DCMAKE_CXX_COMPILER=g++-16 -DCMAKE_C_COMPILER=gcc-16 \
      -DCMAKE_CXX_FLAGS="-std=c++26 -freflection"
cmake --build build-refl --target cista-test && ./build-refl/cista-test

# with the compile-time type hash: add -DCISTA_CT_TYPE_HASH to the flags
# packs:  -DCMAKE_CXX_FLAGS="-std=c++26"                     (GCC 16)
# legacy: -DCMAKE_CXX_FLAGS="-std=c++17"
```

Run-time numbers (3.12): build a program with the four workloads once from
unpatched `HEAD` with `-std=c++17 -O2 -DNDEBUG` and once from the patched
tree with `-std=c++26 -freflection -O2 -DNDEBUG -DCISTA_CT_TYPE_HASH`.
Compare the size and hash of each buffer first, then time them on one
pinned core and count instructions with
`perf stat -e instructions:u`. Subtract a run that only builds the data.

### Appendix D: Sources

- P2996R13, *Reflection for C++26*: <https://isocpp.org/files/papers/P2996R13.html>
- P1061R10, *Structured Bindings can introduce a Pack*: <https://isocpp.org/files/papers/P1061R10.html>
- GCC PR 117783 (P1061 implementation): <https://gcc.gnu.org/bugzilla/show_bug.cgi?id=117783>
- Clang: P1061 marked as implemented: <https://lists.llvm.org/pipermail/cfe-commits/Week-of-Mon-20250217/677152.html>
- Herb Sutter, Sofia 2025 trip report: <https://herbsutter.com/2025/06/>
- isocpp.org, "Reflection voted into C++26": <https://isocpp.org/blog/2025/06/reflection-voted-into-cpp26-whole-new-language-herb-sutter>
- Andreas Fertig, the seven Sofia reflection papers: <https://isocpp.org/blog/2025/09/cpp26-reflection-at-compile-time-andreas-fertig>
- GCC 16 changes: <https://gcc.gnu.org/gcc-16/changes.html>; 16.1 announcement: <https://gcc.gnu.org/pipermail/gcc-announce/2026/000190.html>
- GCC Bugzilla 120775, P2996 meta-bug: <https://gcc.gnu.org/bugzilla/show_bug.cgi?id=120775>
- Bloomberg clang-p2996: <https://github.com/bloomberg/clang-p2996>
- Compiler support matrix (wro.cpp): <https://wrocpp.github.io/toolset/compiler-support/>
- Glaze P2996 notes (spelling differences): <https://stephenberry.github.io/glaze/p2996-reflection/>
- Brno 2026 trip report (code injection moved to C++29): <https://wrocpp.github.io/posts/brno-2026-trip-report/>
- Local verification: GCC 16.2.0, Clang 23.1.2, clang-format 23.1.2.

---

## 15. Implementation status (revision 6)

All phases are implemented on the `reflection` branch, on top of `1d45f71`.
User documentation: [`cpp26.md`](cpp26.md). Later changes:
[`cpp26-improvements-plan.md`](cpp26-improvements-plan.md). The two prototype patches are
superseded.

### 15.1 What is where

| Plan item | Where |
|---|---|
| Feature detection (6.1) | `include/cista/reflection/backend.h` |
| Type model, layout model, names (6.2 L2, 3.15, 7.6) | `include/cista/reflection/type_model.h` |
| Member access without tuples (7.1, 7.2) | `reflection/to_tuple.h` (generated, generator updated), `reflection/for_each_field.h` |
| Customisation detection, verbatim, reachability, error messages with a member path (6.4, 6.5, 8.8) | `include/cista/engine/` |
| `TRACK_POINTERS`, direct loops (6.6, 7.10) | `include/cista/serialization.h` |
| Compile-time type hash, cached run-time hash (7.5) | `include/cista/type_hash/type_hash.h` |
| Tuple-free `static_type_hash`, `equal_to`, bitwise equality (7.3, 7.4) | `type_hash/static_type_hash.h`, `equal_to.h` |
| `member_index<&T::m>()`, `print`, `CISTA_PRINTABLE_NAMED` (7.8) | `reflection/member_index.h`, `reflection/printable.h` |
| Annotations, extension types, bit-fields (7.11, 8.1, 8.6) | `type_model.h` (`cista::attr`, `bit_fields_v`) |
| Schema hash v2, schema evolution, strict enums (8.2, 8.5, 8.7) | `include/cista/reflection/schema.h` |
| `mode::ZERO_PADDING` (8.3) | `mode.h`, `serialization.h` |
| Golden corpus (10.2) | `test/golden/`, `test/golden_test.cc` |
| Behaviour tests (10.3, 10.4) | `test/cpp26_reflection_test.cc`, `test/cpp26_ext_pattern_tu.cc`, `test/compile_fail/`, `test/mixed_backends/` |
| Benchmarks (10.5, 10.6) | `tools/bench/` |
| CMake options, test targets, fuzz replay (9) | `CMakeLists.txt`, `tools/fuzz/replay_main.cc` |
| CI (9) | `.github/workflows/cpp26.yml` |

### 15.2 Decisions taken (section 13)

The plan's recommendation was followed wherever it gave one.

| # | Decision |
|---|---|
| 13.1 | Pack backend kept, as the fallback on GCC 16 without reflection. |
| 13.2 | The generic `serialize`, `deserialize`, `convert_endian_and_ptr`, `check_state`, `recurse` return `detail::generic_tag`. `type_hash` keeps returning `hash_t`; see 15.3. |
| 13.3 | Closed. The run-time type hash is now computed once per type in every build (`WITH_VERSION`, `DEEP_CHECK`). |
| 13.4 | `bool` is verbatim. |
| 13.5 | Superset types accepted; their hashes are pinned in `test/cpp26_reflection_test.cc`. `CISTA_PORTABLE` turns every type the C++17 backend would not accept into a compile error. |
| 13.6 | `type_hash_v` is used for `WITH_VERSION` by default: the golden test checks it against `type_hash<T>()` for every corpus type. Opt-out: `CISTA_NO_CT_TYPE_HASH`. |
| 13.7 | Bases with data only through `[[=cista::attr::reflect]]`. |
| 13.8 | Padding zeroing is a mode (`ZERO_PADDING`), not the default. |
| 13.9 | Reflection-only features exist only in reflection builds; annotation types are undefined elsewhere. |
| 13.10 | The schema hash includes member names. One variant only. |
| 13.11 | Legacy generator frozen at 128 members. |
| 13.12 | Bit-fields are supported in extension types only (8.6): copied with the bytes of their object, compared and hashed by value, their widths in every type hash and the schema hash, a `static_assert` under `SERIALIZE_BIG_ENDIAN`. Plain aggregates still reject them, with a message that names the member. |

### 15.3 Where the implementation differs from the plan

- **`type_hash` overload detection.** Instead of a tag return type, the generic
  `type_hash` takes the map as a template parameter, and a probe overload
  taking a `type_hash_probe_map&` and `T const volatile&` makes a call
  ambiguous whenever another overload exists. This keeps the return type
  `hash_t`, which user overloads compose with `hash_combine`. A second probe
  finds overloads that take the type by value. Cista's own overloads take the
  map as a template parameter, too, so the probes find user overloads for
  Cista's templates.
- **Overloads of the other hooks.** Cista's own `serialize`,
  `convert_endian_and_ptr`, `check_state` and `recurse` overloads return
  `detail::cista_overload` in reflection builds. Any other return type is a
  user overload, also for a concrete Cista type (`array<my_type, 2>`), and
  the engine then assumes nothing.
- **`CISTA_PRINTABLE(cls)` is unchanged** (no automatic names). Its output
  would otherwise depend on the build, and the existing tests pin the
  name-less form. Names come with `CISTA_PRINTABLE_NAMED(cls)` and
  `cista::print`.
- **Binding packs are used on GCC only** and only in C++26 mode. Clang offers
  them as an extension in C++17 mode, which would have changed the backend of
  existing Clang C++17 users.
- **`cista_members()` types are analysed** through the element types of the
  tuple they return (plan 6.3 row 2, "later"). This makes `bitvec`, `nvec`,
  `vecvec`, `pair` and the inheritance pattern verbatim-aware.
- **More containers skip work:** `unique_ptr` targets and `hash_storage`
  entries are skipped when loading, too, and every `recurse` callback skips
  verbatim children. The argument of 6.4 holds: each container's
  `check_state` (or the pointer's) already checked the memory.
- **Skipped members** are left out of `to_tuple`, equality and value hashing,
  not only of the type hashes.
- **`buf::write` appends without zero-filling** (7.14, measured in 15.6).
- **Fuzzing with GCC** uses a replay driver with deterministic mutations
  (`tools/fuzz/replay_main.cc`, target `cista-fuzz-replay`) instead of AFL++.
  All seven fuzz targets ran 20,001 inputs each with the engine under
  AddressSanitizer and UBSan without a finding. The accept/reject comparison
  against the legacy build is covered by the golden test instead: every
  backend loads the committed buffers with all checks on.

### 15.4 Pre-existing issues found by the golden corpus

- Wide strings (`u16string`, `u32string`) wrote their characters without
  aligning them; a buffer that has one after an odd number of bytes failed
  the alignment check on load. **Fixed** at the maintainers' request: the
  characters are aligned for their type. This is the one deliberate change of
  written bytes: it affects only buffers that could not be loaded with checks
  before. `char` strings and every corpus buffer are unchanged.
- `cstring` had no loading hooks at all. With every check on, a buffer whose
  `cstring` points outside the buffer was accepted, and a big-endian buffer
  loaded with a byte-swapped size (and crashed on use). **Fixed**:
  `convert_endian_and_ptr` and `check_state` for `cstring` (bounds, the
  terminating zero, the ownership flag). The wire format is unchanged; the
  corpus gained the two big-endian `cstring` records, written by `1d45f71`.
- `strong<T>` is converted on load because `std::numeric_limits` is
  specialised for it (not through a `strong` overload). The engine mirrors
  this.
- Hash-map entries are built from temporaries, so their padding bytes, and
  unused slots, are not deterministic even with `CISTA_ZERO_OUT`: glibc's
  tcache ignores `M_PERTURB`. `ZERO_PADDING` fixes the output; the corpus uses
  padding-free entry types and zeroes unused slots.
- A `cstring` serializer line (`size = buf.size()`) narrowed silently; fixed
  because the corpus made Clang warn.

### 15.5 Not done

- The GCC bug of 3.6 is reported upstream (PR 127002) but not fixed, so the
  workaround stays. The regression test is "same-shaped function-local classes".
- The new CI workflow has not run on GitHub. It uses the `gcc:16` container.
- MSVC was not built. Clang: see 15.7.

### 15.6 Measurements of the implementation

Same machine and method as 3.12 and 3.13 (instruction counts with
`perf stat`, user space). Baseline: `1d45f71` built as C++17. All builds
printed the same output size and hash for every workload
(`tools/bench/compare.py`). Committed: `tools/bench/baseline-legacy-cxx17.txt`,
`tools/bench/results-engine.txt`.

Run time, instructions per operation, `-O2`, after the `buf::write` change
below:

| Workload | Save: baseline → engine | Load: baseline → engine |
|---|---|---|
| pods | 460.5 M → 14.5 M (32×) | 894.0 M → 552 |
| pods, big endian | 478.5 M → 176.5 M (2.7×) | 974.0 M → 692.0 M (1.4×) |
| recs | 164.4 M → 82.7 M (2.0×) | 421.5 M → 123.2 M (3.4×) |
| forest | 258.0 M → 69.1 M (3.7×) | 222.5 M → 50.5 M (4.4×) |
| forest, `DEEP_CHECK` | 253.2 M → 69.1 M (3.7×) | 362.0 M → 61.5 M (5.9×) |
| deep nesting | 31.0 M → 22.8 M (1.4×) | 59.2 M → 34.0 M (1.7×) |
| hash map of plain entries | 16.7 M → 0.62 M (27×) | 56.9 M → 5.7 M (9.9×) |
| hash map with string keys | 18.9 M → 16.1 M (1.2×) | 34.5 M → 32.8 M (1.1×) |
| strings | 37.1 M → 33.7 M (1.1×) | 68.8 M → 68.4 M |
| raw pointers | 84.5 M → 81.9 M (1.03×) | 88.9 M → 69.2 M (1.3×) |
| msg | 670 → 510 | 1,004 → 590 |
| msg `WITH_VERSION` | 7,968 → 617 (13×) | 8,210 → 599 (14×) |
| msg `WITH_VERSION \| WITH_INTEGRITY` | 8,562 → 1,190 | 8,688 → 1,085 |

No row is slower than the baseline (invariant 7). The C++17 build of this
branch gains too, from the cached type hash and from `buf::write`
(`msg WITH_VERSION` save 7,968 → 627, strings save 37.1 M → 31.3 M).

Compile time of the wide-struct benchmark (3.13), compiler instructions and
CPU seconds (the machine was shared, so CPU seconds are noisy):

| Build | `-O0` | `-O2` |
|---|---|---|
| Baseline, C++17 | 270.7 G / 46.8 s / 6.9 MB text | 213.2 G / 47.4 s / 184 KB |
| This branch, C++17 (legacy) | 116.1 G / 25.7 s / 2.2 MB | 121.2 G / 27.9 s / 179 KB |
| This branch, C++26 packs | 16.8 G / 3.4 s / 286 KB | 33.2 G / 6.1 s / 164 KB |
| This branch, reflection engine | 16.0 G / 3.3 s / 104 KB | 23.3 G / 4.7 s / 63 KB |

- C++17 users compile wide structs 2.3× faster too: member iteration no longer
  builds a tuple of pointers from the tuple of references.
- The engine is cheaper to compile than packs at both levels (−5% compiler
  instructions at `-O0`, −30% at `-O2`), which is the Phase 2 exit
  criterion. Getting there took three changes, all driven by how GCC 16
  evaluates reflection: (1) `nonstatic_data_members_of` and `annotations_of`
  are by far the most expensive queries, so each type is scanned once
  (`type_scan_v`), the scan keeps the member list for `fields_v`, and
  `data_class` asks `bases_of` first; (2) consteval calls are not memoised,
  so everything used per member is a variable template; (3) both operands
  of `if constexpr (a && b)` are instantiated, so expensive ones are nested.
- Peak memory: 349–377 MB for both C++26 backends, against 3.3–4.0 GB.

`buf::write` (7.14). An experiment with a non-initialising allocator showed
that the zero-fill of `resize` cost 12% of the instructions of saving
`forest` (62.9 M → 55.4 M) and about 8% of the time of saving `pods`.
Decision: `buf::write` now appends with `insert` when the buffer type offers
it (`std::vector` does), and zero-fills only the alignment gap; other buffer
types (`cista::mmap`) keep `resize`. The bytes are the same. The second item,
unchecked positional writes, would change the target interface that users
implement; it is not done.

### 15.7 Clang

The legacy backend was built with Clang 23.1 and the repository's
`-Weverything -Werror` flags, plus `-Wno-lifetime-safety*` for Clang 23's new
warnings, which fire in code that this work did not touch (3.8). With
libstdc++ and with libc++: `cista-test` (C++17), `cista-test-26` (C++26,
which is the legacy backend on Clang) and `cista-test-single-header` pass.

The golden corpus showed one more pre-existing property: canonical type
names come from `__PRETTY_FUNCTION__` and differ between compilers (`long`
against `long int`, ratio and clock spellings), and they enter the type
hashes of enums, floats, `chrono` types and `strong` tags. So `WITH_VERSION`
buffers of such types are not portable between GCC and Clang, today as
before. On Clang the golden test therefore checks only the buffers without a
type hash; those are byte-identical to GCC's.

### 15.8 Review after the merge of `master` (revision 6)

A review of the implementation found the following errors. All are fixed and
have a regression test in `test/cpp26_reflection_test.cc` or
`test/compile_fail`. Buffers and type hashes are the same as in the C++17
release. Only values that were wrong or incomplete change: `ZERO_PADDING`
output where padding was missed, `cista::hashing` of structs with C-array
members, and the schema hash of types whose members it did not describe.
Schema hashes of plain structs, containers and extension types are unchanged.

Wrong data or missing checks:

| Error | Now |
|---|---|
| `ZERO_PADDING` zeroed members that a derived class keeps in the tail padding of its base (every backend), and did not zero the padding of `tuple`, of the hash map header and of bit-fields | Bytes of other members are protected while a member is written; the padding is zeroed |
| `skip` on a bit-field or on a `[[no_unique_address]]` member also cleared its neighbours | Only the bits and bytes of the skipped member are cleared |
| User overloads for concrete Cista types, and overloads that take `serialization_context<Target, Mode>&`, were not called when the engine found the type verbatim | Detected by return type (15.3) |
| A pointer written by the custom serializer of a union was lost, because the walk took unions for raw bytes | The overload is asked for first |
| With a user `check_state` for a container, or for the pointer in a `unique_ptr`, the elements were loaded without a bounds check | The engine visits and checks every element of such a type |
| `strict_enum` and `strict_flags` were checked for direct members only | Checked wherever the enum is stored |
| C-array members were hashed by address (`cista::hashing`) | Hashed by value |
| `CISTA_COMPARABLE` ignored bit-fields | Compared by value |

Hashes and layouts:

| Error | Now |
|---|---|
| `WITH_VERSION` could differ from `type_hash<T>()` for by-value overloads and overloads for Cista templates | Both probes of 15.3 |
| The run-time type hash of a C array inside a container (`pair<int[3], int>`) differed from the C++17 release | Restored, with pinned values |
| The schema hash did not describe the members of class templates, unions, `cista_members()` types and classes with a custom serializer | Described |
| `layout_at_version_t` dropped `skip`, bit-fields, `alignas` and `[[no_unique_address]]` | Kept; a layout that cannot be reproduced is a compile error |

Compile errors: types with reference members can be compared, hashed and
visited again; an anonymous union no longer breaks the schema hash; nested
bit-fields under `SERIALIZE_BIG_ENDIAN` and nested types under
`CISTA_PORTABLE` are rejected instead of passing silently.

The padding of `cista_members()` types is zeroed where it is known, because
such a type may leave out members on purpose: always with reflection, for
trivially copyable types if the compiler has `__builtin_clear_padding`, and for
types that name the members they leave out in `cista_unlisted_members()`
(`bitvec` does). Known limitation: without reflection, the padding of all other
`cista_members()` types is copied as it is.

Not part of this work: `cista::optional` never destroys its value (on `master`,
too), so an optional string leaks. The golden test frees its string itself, to
keep the valgrind jobs clean.

The review also added these optimisations. The bytes are the same.

- Children of a checked object get no bounds and alignment check of their own
  (`des_children_checked_v`, off with `CISTA_NO_CHECK_ELISION`). Cista's hooks
  keep the check when user code calls them directly.
- `DEEP_CHECK` runs its second pass only if it can find something
  (`needs_second_pass_v`): the root reaches a pointer, or loading converts
  values in place.
- Elements of vectors with `Indexed` storage are loaded as a block.
- The header of a vector or string is one write to the target.
- Integer vectors and wide strings are converted in blocks of 64 elements.

Measurements (`-O2`, instructions per operation, same machine and method as
15.6, whose tables show the state before this review). Baseline: `1d45f71`
built as C++17. All builds wrote the same bytes.

| Workload | Save: baseline → engine | Load: baseline → engine |
|---|---|---|
| pods | 460.5 M → 14.5 M (31.8×) | 1138.0 M → 482 |
| pods, big endian | 478.5 M → 176.5 M (2.7×) | 974.0 M → 48.0 M (20.3×) |
| indexed pods (new) | 212.6 M → 3.6 M (58.8×) | 284.5 M → 482 |
| integers, big endian (new) | 138.6 M → 47.3 M (2.9×) | 105.0 M → 30.0 M (3.5×) |
| recs | 164.4 M → 74.9 M (2.2×) | 421.5 M → 86.4 M (4.9×) |
| forest | 258.9 M → 72.1 M (3.6×) | 219.5 M → 41.0 M (5.4×) |
| forest, `DEEP_CHECK` | 259.0 M → 69.6 M (3.7×) | 353.5 M → 41.0 M (8.6×) |
| deep nesting | 31.2 M → 20.6 M (1.5×) | 59.6 M → 19.6 M (3.0×) |
| hash map of plain entries | 16.7 M → 0.62 M (27.2×) | 56.9 M → 5.7 M (9.9×) |
| hash map with string keys | 18.9 M → 14.4 M (1.3×) | 34.5 M → 24.5 M (1.4×) |
| strings | 37.1 M → 29.7 M (1.2×) | 68.8 M → 45.2 M (1.5×) |
| wide strings (new) | 67.9 M → 15.0 M (4.5×) | 92.0 M → 18.5 M (5.0×) |
| raw pointers | 83.1 M → 73.7 M (1.1×) | 90.6 M → 42.6 M (2.1×) |
| msg | 676 → 488 (1.4×) | 1,004 → 492 (2.0×) |
| msg `WITH_VERSION` | 7,960 → 592 (13.4×) | 8,204 → 496 (16.5×) |
| msg `WITH_VERSION \| WITH_INTEGRITY` | 8,554 → 1,171 (7.3×) | 8,682 → 971 (8.9×) |

No row is slower than the baseline. Compared with the state before the
review, saving `forest` takes 4% more instructions; every other row is better
or equal (within 1%). Compiling the wide-struct benchmark takes 1–2% more compiler
instructions with the engine, 1–4% more with packs and 0.5% fewer as C++17.

Verified with GCC 16.2 on every configuration of the CI workflow: reflection
(also conservative, with the run-time type hash, and as a Debug build under
valgrind), packs, legacy C++17, C++23 and C++26, the single header, mixed
backends, the compile-fail tests and the fuzz replay under AddressSanitizer
and UBSan.
