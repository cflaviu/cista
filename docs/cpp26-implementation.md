# C++26 reflection engine

Cista is a C++17 library. Compiled as C++26 by GCC 16 or newer with
`-freflection`, it reads types with static reflection (P2996) and analyses them at
compile time. More types work without extra code, and the generated code leaves
out work that the analyses prove unnecessary.

*Baseline* means the original `master` of Cista++, commit
[`4d94489`](https://github.com/felixguendling/cista/commit/4d944895df53532dda89415d2ffbf3880001dad9)
(2026-12-23 19:54:29 UTC), the last one before this work.

**Using it:**
[1 Overview](#1-overview) ·
[2 Getting started](#2-getting-started) ·
[3 Supported types](#3-supported-types) ·
[4 Annotations](#4-annotations) ·
[5 Names and printing](#5-names-and-printing) ·
[6 Hashes and versions](#6-hashes-and-versions) ·
[7 Deterministic output](#7-deterministic-output) ·
[8 Changes for existing code](#8-changes-for-existing-code)

**How it works:**
[9 Reading a type](#9-reading-a-type) ·
[10 Engine](#10-engine)

**Reference:**
[11 Performance](#11-performance) ·
[12 Tests](#12-tests) ·
[13 Known limits](#13-known-limits) ·
[14 Source map](#14-source-map) ·
[15 Background](#15-background)

## 1. Overview

The first column is the baseline, built as C++17. The other three are the builds of
this version. Both C++26 columns need GCC 16.

| | Baseline | C++17 | C++26 | C++26 and `-freflection` |
|---|---|---|---|---|
| Wire format | reference | identical ¹ | identical ¹ | identical ¹ |
| Save speed: mean, median ² | 1× | 4.0×, 2.7× | 3.9×, 2.7× | 7.2×, 5.4× |
| Load speed: mean, median ² | 1× | 12×, 15× | 12×, 16× | 20×, 27× |
| Compile time, 30 wide structs (section 11.2) | 28.3 s | 4.5 s | 4.5 s | 4.9 s |
| More than 128 members, empty bases, C-array members (section 3) | no | no | yes | yes |
| Bases with data, private members | `cista_members()` | `cista_members()` | `cista_members()` | `cista_members()` or an annotation |
| Skipped members, strict enums, schema hash | no | no | no | yes |
| Member names at compile time | no | no | no | yes |
| Type hash as a constant | no | GCC 12 or newer | yes | yes |
| `mode::ZERO_PADDING` | no | yes ³ | yes ³ | yes |

¹ Except some wide strings and unused `rtree` entries (rule 1 below).

² Geometric mean and median of the speedups over the workloads of section 11.1, with
GCC 16 at `-O2`. When saving to memory, the two `msg-version` workloads gain more than all
others and lift the mean: the median is what a typical workload gains.

³ Some types with `cista_members()` need a hook (section 7).

Clang and MSVC use the C++17 implementation in every language mode. The changes of
sections 7, 8.1 and 10.5 apply to them as well.

Three rules hold in every build, with the exceptions named here:

1. **The wire format does not change.** For every type that C++17 accepts, all
   builds of a compiler produce the same type hashes and the same bytes. Compared
   with the baseline, only two things differ: some wide strings, whose old buffers
   could not be loaded, and unused `rtree` entries, which carry no data (section 8).
   Between compilers, some type hashes differ, as they did before (section 13).
2. **Unknown means "do the work".** An analysis only skips something it can prove
   to be redundant. It assumes nothing about types with user-written serialization
   functions.
3. **No member is lost silently.** A type that cannot be read completely is a compile
   error, when saving and when loading. C++26 builds without reflection miss one case
   (section 13), and all builds without it rely on a complete hook for `ZERO_PADDING`
   (section 7).

Rules 1 and 2 have one condition in reflection builds: user-written functions must
be overloads (section 8.2). The engine leaves out a specialization that returns
`generic_tag<T>` without a diagnostic, and the output then differs.

## 2. Getting started

With the sources in `cista/`:

```sh
g++-16 -std=c++26 -freflection -O2 -Icista/include main.cc
```

```cpp
#include "cista/serialization.h"

namespace data = cista::offset;

class [[=cista::attr::reflect]] route {  // reads private members, too
public:
  route() = default;
  route(data::string name, data::vector<std::int32_t> stops)
      : name_{std::move(name)}, stops_{std::move(stops)} {}
  data::string const& name() const { return name_; }

private:
  data::string name_;
  data::vector<std::int32_t> stops_;
  [[=cista::attr::skip]] std::int64_t cache_{0};  // not stored
};

int main() {
  constexpr auto const MODE =
      cista::mode::WITH_STATIC_VERSION | cista::mode::WITH_INTEGRITY;
  auto const s1 = route{"S1", {1, 2, 3}};
  auto const buf = cista::serialize<MODE>(s1);
  auto const* loaded = cista::deserialize<route, MODE>(buf);
  return loaded->name() == "S1" ? 0 : 1;
}
```

Existing code needs no annotations: plain structs work as before. Before you
switch, read section 8.

**Single header.** `cista.h` works in the same way, if it was generated from this
version. `cmake --build build --target cista-single-header` writes it to the build
directory, with every CMake generator. The `cista.h` of a release from before this
work has no engine.

**CMake.** The `cista` target stays at C++17 and never adds `-freflection`. Your
own target decides:

```cmake
target_link_libraries(app PRIVATE cista)
target_compile_options(app PRIVATE -std=c++26 -freflection)
```

The CMake options `CISTA_REFLECTION` and `CISTA_BINDING_PACKS` take `AUTO`, `ON` or
`OFF`. `OFF` defines the matching `CISTA_NO_*` macro for users of the target. `ON`
fails at configure time if the compiler lacks the feature.

**Macros.** `static_assert(CISTA_HAS_REFLECTION);` checks that reflection is active.
`CISTA_BACKEND` is 2 with the reflection engine, 1 with binding packs and 0 with the
C++17 implementation (section 9.1).

| Define | Effect |
|---|---|
| `CISTA_NO_REFLECTION`, `CISTA_NO_BINDING_PACKS` | never use that backend (section 9) |
| `CISTA_PORTABLE` | types that C++17 cannot read are compile errors in C++26 builds, too |
| `CISTA_NO_CT_TYPE_HASH` | compute type hashes at run time |
| `CISTA_NO_VERBATIM`, `CISTA_NO_PTR_ELISION`, `CISTA_NO_CHECK_ELISION` | turn off one analysis (section 10.3) |
| `CISTA_NO_DIRECT_SAVE`, `CISTA_NO_PREFETCH`, `CISTA_NO_PREDICTION`, `CISTA_NO_BLOCK_ORDER`, `CISTA_NO_BYTE_PERMUTATION` | turn off one technique of section 10.4 |
| `CISTA_ENGINE_CONSERVATIVE` | turns off all eight; the output does not change |
| `CISTA_NO_HUGE_PAGES` | never ask Linux for pages of 2 MB, in any build (section 10.5) |
| `CISTA_NO_SSE` | compare the rectangles of an `rtree` number by number, in any build (section 10.5) |
| `CISTA_NO_VISITED_BITS` | `DEEP_CHECK` remembers all visited objects in a `std::set`, in any build (section 10.3) |

**CUDA.** If `__CUDACC__` is defined, reflection is never used, whatever the flags.

## 3. Supported types

| Type | C++17 | C++26 | C++26 and reflection |
|---|---|---|---|
| Plain aggregate, up to 128 members | yes | yes | yes |
| More than 128 members | no | yes | yes |
| Empty base class | no | yes | yes |
| All data in one base class (`struct d : b {}`) | no | yes | yes |
| C-array members (`int a[3]`) | no ¹ | yes | yes |
| Bases with data, private members, non-aggregates | `cista_members()` | `cista_members()` | `cista_members()` or `reflect` |
| Bit-fields, anonymous struct or union members | no | no | `reflect` |

¹ Except arrays with one element, and arrays that `cista_members()` returns. They
have the same hashes in every build.

`reflect` is the annotation of section 4. The hashes of types that only C++26
builds accept are new wire format and are pinned by tests.

Saving or loading these types is a compile error, because data would be lost or read
wrongly:

- **Data members in more than one class of the hierarchy.** Mark the type `reflect` or
  implement `cista_members()`. Comparing, hashing, printing and `for_each_field`
  reject such a type, too.
- **Inherited members that are not public.** The same two solutions apply. With
  `reflect`, mark both classes.
- **A plain struct that holds a type which is not standard-layout**: as a member, in
  an `array`, in a `pair` or in a C array. A plain aggregate must be a standard-layout
  type, as in the baseline, and such a struct is not. A `reflect` type with members in
  two classes, or with public and private members, is not standard-layout. The same two
  solutions apply to the struct that holds it.
  Holding the type in a `vector`, `unique_ptr`, `optional`, `tuple`, `variant` or hash
  map has no such effect.
- **All members inherited from a class with serialization functions of its own**,
  such as `struct ids : vector<int> {}`. Read member by member, those functions
  would not be called. Mark the type `reflect`, make the base class a member, or
  implement `cista_members()` or the functions for the type. Without reflection, a
  C++26 build finds this for Cista's containers only: if the base is a class of
  yours, it reads the members and does not call your functions.

If a type has no serializer, the error when saving names the path to it. `[]` is an
element or the content of a container, `::first` and `::second` are the parts of a pair,
and `<1>` is the second type of a tuple or variant:

```
cista: app::graph::edges[]::f (type app::foo) has no serializer; implement
cista_members() or serialize() for it, or mark it [[=cista::attr::reflect]]
```

If a struct is not standard-layout because of a member, the path leads to the member if
Cista cannot read the member's type either. If it can, because the type is marked
`reflect` for example, the path ends at the struct.

The error when loading has the same form, but its path starts at the type that cannot be
read or at the struct that holds it:

```
cista: app::holder::t_ (type app::secret) cannot be loaded; implement
cista_members() or deserialize() for it, mark it [[=cista::attr::reflect]], or
implement an empty check_state() if loading has nothing to do
```

Without reflection, the messages do not name the type: look for it in the compiler's
list of instantiations.

One function of your own for a type is enough to load it: `deserialize`,
`convert_endian_and_ptr`, `check_state` or `recurse`. If loading has nothing to do, use
an empty `check_state`: Cista still checks that the object lies in the buffer, which an
empty `deserialize` can prevent.

A type that only has a `serialize` of its own can be loaded, too: Cista then checks that
it lies in the buffer, and converts and checks nothing inside of it. If that function is
limited to one target or mode, see section 13.

For a struct that Cista can read, a `check_state` of your own is an additional check:
Cista still converts and checks the members. For a `cista::strong` type it is not. Any
function of your own for the `strong` type takes over its value, so a `check_state` alone
switches off Cista's check of a string or pointer inside, also with `DEEP_CHECK`. To keep
that check, add a `recurse` that visits the value. Numbers and enums are an exception:
Cista still converts the byte order of the value, unless your function is a
`convert_endian_and_ptr` or a `deserialize`, so a `recurse` must not visit them:

```cpp
using name = cista::strong<cista::offset::string, struct name_>;

template <typename Ctx>
void check_state(Ctx const& c, name* el) {
  c.require(!el->v_.empty(), "name is empty");
}
template <typename Ctx, typename Fn>
void recurse(Ctx&, name* el, Fn&& fn) {
  fn(&el->v_);
}
```

`check_state` runs before the value is converted and checked. So it must not follow
pointers inside of it.

## 4. Annotations

| Annotation | On | Effect |
|---|---|---|
| `reflect` | a class | its direct bases and all its members are read, private ones included |
| `skip` | a member of a `reflect` type | the member is not stored |
| `strict_enum`, `strict_flags` | an enum type or a member | loading rejects values that no enumerator has |
| `since{N}` | a member | schema evolution (section 6) |

All of them are in the namespace `cista::attr`:

```cpp
struct [[=cista::attr::reflect]] account : base {  // bases, private members
  account() = default;
private:
  std::int64_t balance_;
  [[=cista::attr::skip]] std::int64_t cache_;      // written as 0
  [[=cista::attr::strict_enum]] state state_;      // checked on load
};
```

Annotations exist only in reflection builds. Other builds reject code that uses
them instead of reading the type differently.

**`reflect`** (on a type) serializes the direct bases first, then all members,
private ones included. The hash and the bytes are the same as with a
`cista_members()` that lists the base first. A base class is read like a member of
its type: if it has private members, it needs `reflect` or `cista_members()` itself.
Polymorphic types, virtual bases, and unions that hold pointers or containers are
rejected. A type with reference members cannot be serialized, but it can be compared,
hashed and visited, by the value that the reference names.

**Bit-fields** of such types are copied with the bytes of their object, and compared
and hashed by value. Their widths are part of every hash. `for_each_field` and
`to_tuple` leave them out, because they cannot be bound to a reference.
`SERIALIZE_BIG_ENDIAN` is a compile error for them, because the bit order depends on
the ABI.

**`skip`** (on a member of a `reflect` type) excludes the member:

- It is written as 0 and left out of `cista::hashing` and `cista::equal_to`. Its
  type must tolerate being all zero.
- Loading throws if it is not 0 in the buffer. If you change a loaded object in
  place, reset its skipped members before you store the buffer again.
- All hashes of section 6 cover its position and size, and the two type hashes its
  alignment as well. Adding, removing, moving or resizing a skipped member therefore
  invalidates older buffers. Renaming it does not.
- Unused storage that could hold a skipped member is written as 0, too: free slots
  of a hash map or set, an empty `optional`, and the rest of a `variant`. Members
  that share bytes with a skipped member keep their values.
- Inside a union it is a compile error. Mark the union member itself `skip`, or
  implement `serialize()` for the union.
- In a type with `cista_members()` it is a compile error. Leave the member out of
  `cista_members()` instead: it is then copied as it is, not written as 0.

**`strict_enum`, `strict_flags`** make loading throw if a value is not an
enumerator, or has bits that no enumerator has. On an enum type, they apply wherever
a value is stored, except in a union: unions are copied as they are and never
checked. On a member, they apply to an enum, an enum bit-field or an array of enums.
On any other member, such as a `vector` of enums, they are a compile error: mark the
enum type instead. In types with `cista_members()` they also cover members that are not
listed.

`mode::UNCHECKED` and `mode::CAST` turn off the load checks for `skip` and strict
enums.

## 5. Names and printing

Reflection builds only. `cista.h` contains all of it. With the separate headers,
`print` and the `CISTA_PRINTABLE` macros need `cista/reflection/printable.h`, and
`member_index` needs `cista/reflection/member_index.h`:

```cpp
cista::field_names<point>();         // {"x", "y"}
cista::qualified_name<point>();      // "geo::point"
cista::for_each_field_named(p, [](std::string_view name, auto& value) {});
cista::member_index<&point::y>();    // 1, at compile time
cista::print(std::cout, p);          // {x=1, y=2}
```

`CISTA_PRINTABLE_NAMED(cls)` defines `operator<<` with member names.
`CISTA_PRINTABLE(cls)` prints values only, so that its output does not depend on the
build.

`member_index<&T::m>()` rejects types with `cista_members()`, which decides the
order of the members at run time. Use `cista::member_index(&T::m)` for them.

## 6. Hashes and versions

A buffer can store a hash of its type, which loading compares:

| Hash | Mode | Covers | Computed |
|---|---|---|---|
| `type_hash<T>()` | `WITH_VERSION` | structure | constant with GCC 12 or newer, else at run time |
| `static_type_hash<T>()` | `WITH_STATIC_VERSION` | structure, combined in another order | constant |
| `schema_hash_v<T>` | `WITH_SCHEMA_HASH` | structure, names and layout | constant, reflection only |

**Pin the wire format.** `cista::type_hash_v<T>` is the type hash as a constant:

```cpp
static_assert(cista::type_hash_v<my_root> == 0x226b2558b4431676ULL,
              "the wire format of my_root changed");
```

It needs GCC 12 or newer, in any language mode from C++17, and the hash function WYHASH
(the default) or FNV1A. `type_hash<T>()` is computed at run time in two more cases: once,
if the type graph is too large for the constant evaluator (about 8,000 types, 300 nested
levels, or 65,000 members and array elements in total), and on every call, if a type
in the graph has a user `type_hash` overload, which may return something else each
time. In these two cases `type_hash_v<T>` does not compile, and
`cista::has_ct_type_hash_v<T>` is `false`. Neither of the two exists with Clang, MSVC or
an older GCC: check `CISTA_HAS_CT_TYPE_HASH` first in portable code.

**Schema hash.** `type_hash` ignores member names. After swapping two members of the
same type, old data loads into the wrong members. A member that was renamed because
its meaning changed goes unnoticed, too. `WITH_SCHEMA_HASH` also covers member names,
offsets, sizes, alignments and qualified type names. It describes every reachable
user type, including unions and types with their own `serialize`. Templates of Cista
and the standard library are described by name and arguments.

- It cannot be combined with `WITH_VERSION` or `WITH_STATIC_VERSION`.
- Builds without reflection read such buffers with `SKIP_VERSION`.
- It always uses FNV-1a, whatever `CISTA_HASH` is.
- `cista::schema_string<T>()` returns the text that is hashed.

**Schema evolution (prototype).** `[[=cista::attr::since{N}]]` marks a member that
was added in version N. `cista::layout_at_version_t<T, V>` is the layout that a
version-V writer used, and `cista::migrate<T>(old)` copies the members by name. This
works for flat structs only. The old layout keeps skipped members, bit-fields,
`alignas` and `[[no_unique_address]]`. One that cannot be reproduced, such as that of a
packed type, is a compile error.

## 7. Deterministic output

By default, bytes that carry no data are copied from memory as they are, except those
of unused `rtree` entries (section 8.1).
`mode::ZERO_PADDING` writes them as 0: padding, unused hash-map slots, unused `optional`
and `variant` storage, and unused entries of `rtree` nodes. Stray memory then does not
reach a file, except through the two cases below: unions, and types with
`cista_members()` whose padding is not known. Older readers accept these buffers.
Members that a derived class keeps in the tail padding of its base are not padding and
keep their value. Unions are always copied as they are, because nobody knows which
member is active: set all their bytes if the output has to be deterministic.

A type may leave members out of `cista_members()` on purpose. Those keep their
value, so a gap between listed members is only zeroed if it is known to be padding:

| Type with `cista_members()` | Reflection | Other builds |
|---|---|---|
| Trivially copyable | zeroed | zeroed if the compiler has `__builtin_clear_padding` or the type has the hook |
| Not trivially copyable | zeroed | zeroed if the type has the hook, else copied |

The hook is `cista_unlisted_members()`:

```cpp
struct bits {
  auto cista_members() { return std::tie(blocks_); }
  auto cista_unlisted_members() { return std::tie(size_); }
  data::vector<std::uint64_t> blocks_;
  std::uint32_t size_{0};  // copied, but not part of the type hash
};
```

Name **every** member that is left out, those of base classes included: builds
without reflection take a forgotten member for padding and write it as 0. Derived
classes do not inherit the hook.

## 8. Changes for existing code

### 8.1 In every build, C++17 included

**Source changes:**

- **`type_hash`:** overloads for your own types keep working. An explicit
  specialization no longer compiles: write an overload. A forward declaration in the
  old form no longer links: include `cista/type_hash/type_hash.h`.
  With GCC 12 or newer, declare the overload before the first use of `type_hash_v` for
  the type. That use fixes the constant, and `type_hash<T>()` then ignores a later
  overload without a diagnostic.
- **Loading a type that Cista cannot read** no longer compiles, such as a class with
  private members or with data in two classes. Before, only saving it was an error:
  loading accepted every buffer, and neither converted nor checked the pointers inside
  the type. Implement `cista_members()` or `deserialize()` for it, or an empty
  `check_state()` if loading has nothing to do. With `DEEP_CHECK`, this includes the
  types that non-owning pointers point to.
- **Bit-fields without reflection** no longer compile, whatever reads the members.
  Before, only loading failed to compile: saving threw an exception, and
  `cista::equal_to` could find two equal objects different. Use `reflect`. Without
  reflection, give the struct a constructor, `operator==`, a member function `hash()`,
  and `serialize` and `deserialize` of its own: Cista does not read the members of
  such a class. (For an aggregate, `cista::equal_to` ignores `operator==`.)
- **`serialization_context`** has a third template parameter, `TrackPointers`, with
  the default `true`, and cannot be copied any more.
- **Removed:** `serialization_context::compare`, and `cista::remove_all` for
  strings.

**Values and output:**

- **Static type hashes** contain the size of C arrays, and the size type of a vector if
  it does not have 4 bytes. Buffers with such types that an older version wrote with
  `WITH_STATIC_VERSION` have to be written again.
- **A value with a larger alignment than the header** (`WITH_VERSION` or `WITH_INTEGRITY`
  alone, and an alignment of 16 or more) is loaded from where it has been saved.
- **`cista::hashing`** hashes C arrays by value. A `char` array hashes like the
  string it holds, up to its first zero: `char name[16] = "abc"` now hashes like
  `"abc"`, which it compares equal to. `""` hashes like an empty string, and a
  literal with a zero inside like its first part: `"a\0b"` like `"a"`. Stored hashes
  of `char` arrays, of these two kinds of literals and of structs with C-array
  members change. Those of all other string literals do not.
- **`CISTA_PRINTABLE`** prints C arrays as `[7, 8, 9]` instead of an address. `char`
  arrays are still printed as text, but never beyond their end.
- **Wide strings:** the characters of `u16string` and `u32string` are aligned in the
  buffer. This changes only buffers in which they landed on a misaligned offset, and
  those failed the alignment check on load.
- **`cista::mmap`:** the destructor no longer waits until the content is on the disk, which
  took most of the time to save. Every program still sees the complete file at once, and
  the system writes it to the disk some time later, as with `cista::file`. But after a power
  failure or a crash of the system, the file can be incomplete. Call `sync()` before the
  mapping is destroyed if this matters. For `cista::mmap_vec`, this is `v.mmap_.sync()`.
  `cista::write()` has no mapping to call it for: map the file again with
  `protection::MODIFY`, and call `sync()` for that.
- **`rtree`:** entries that are not in use are written like empty ones, with their
  coordinates, and freed nodes are cleared, so that deleted data does not reach a
  buffer. This does not include `mm_rtree` (section 13).
- **Hash maps and sets:** a copy may be saved with other bytes than before, but never with
  more. Its entries are in the same slots as those of the original, if nothing is gained by
  inserting them again (section 10.5). Free slots are copied, too, with what deleted entries
  have left there. `ZERO_PADDING` clears them when saving. A table of 4 MB or more with many
  deleted entries does not grow any more, so it is saved with fewer bytes.
- **`SERIALIZE_BIG_ENDIAN`** converts floating-point numbers, enums and the number of bits
  in a `bitvec`, too. Before, they kept the byte order of the machine. Big-endian
  buffers with such values that an older version wrote have to be written again: the
  type hash does not notice the difference.

**Files and memory:**

- **Saving to a `cista::file`** keeps up to 4 MB of the output in memory until
  `serialize()` returns, and writes large arrays after their elements (section 10.5). So
  `serialize()` may only notice at its end that the disk is full. It throws the same
  exceptions as before.
- **Memory blocks of 4 MB or more**, also those of vectors and hash tables, ask Linux for
  pages of 2 MB (section 10.5). They can take up to 2 MB more memory than they need.
  `CISTA_NO_HUGE_PAGES` turns this off.
- **`rtree::search()`** may test many entries of a node before it calls your function for the
  first of them (section 10.5). So the function must not change the tree, not even delete
  the entry that it gets.

**Stricter loading** (not with `UNCHECKED` or `CAST`):

- **`cista::strong`** with a value that is not a number, such as a string or a pointer:
  the value is checked. Before, loading ignored it. If you have a function of your own
  for the `strong` type itself, such as `serialize` or `convert_endian_and_ptr`, nothing
  changes: that function is responsible for the value. There is one exception: loading
  does not find a `serialize` that accepts only a target of your own, or only an
  unrelated mode (section 13). If it saves something other than the value, add an empty
  `check_state` for the `strong` type. Otherwise the buffer is loaded as if it held the
  value.
- **`bitvec`** must have exactly the blocks that its number of bits needs.
- **Owned memory:** all vectors, strings, `unique_ptr`s and hash tables together cannot
  own more bytes than the buffer has. So a small buffer cannot make loading visit the
  same elements again and again.
- **Everything that has been converted** is checked once more in a second pass, also
  without `DEEP_CHECK` (section 10.3). Your own hooks see both passes. The engine leaves
  the second pass out for data in the usual order, unless a function of yours takes
  part (section 10.4).
- **Your own containers** can have a function `bool cista_is_consistent() const`. Loading
  calls it after the members have been converted and checked.
- **`rtree`** must have a valid structure: node kinds and sizes, links, height (at most 64
  levels), number of entries and the free list.

If the flag of a container that says who owns its memory is neither 0 nor 1, the error
is now the one for a wrong owner, such as "vec self-allocated", not "valid bool".

**New:** `rtree` works with `SERIALIZE_BIG_ENDIAN`, and so does a `strong` string or
vector. A `strong` raw pointer is converted when loading. `free_self_allocated` frees the
value of a `strong`. `cstring` and `std::pair` work with `WITH_VERSION`.
`cista::type_hash_map_t` names the map that `type_hash` overloads take.
`reserve(n)` of a hash map or set makes space for `n` entries in total, which makes it
faster to fill. The table gets the capacity that it would also have after growing.

### 8.2 In reflection builds only

The engine asks the compiler which function a call would pick (section 10.1). Code
that customizes `serialize`, `deserialize`, `convert_endian_and_ptr`, `check_state` or
`recurse` must follow three rules:

- **Write overloads, not specializations.** The engine does not see specializations.
  One that returns `void` does not compile. One that returns `generic_tag<T>` compiles
  and is left out **without a diagnostic**.
- **Do not end a function that returns `void` with** `return cista::serialize(...);`:
  that does not compile. Drop the `return`, or return `auto`.
- **Forward declarations** of Cista's generic functions must return
  `cista::detail::generic_tag<T>`, with the `T` of the parameter. It is `void` in
  other builds, so this declaration works everywhere.

The return type of an overload is free.

Loading can call `cista_is_consistent()` and `cista_members()` more often than before for
the same object: once for the prediction of section 10.4, and again if that fails.

An overload in the accepted form:

```cpp
struct handle {
  std::int32_t fd_;
  data::string name_;
};

template <typename Ctx>
void serialize(Ctx& c, handle const* el, cista::offset_t const pos) {
  c.write(pos + offsetof(handle, fd_), std::int32_t{-1});  // not stored
  cista::serialize(c, &el->name_, pos + offsetof(handle, name_));  // no `return`
}
```

### 8.3 Mixing builds

Translation units with and without reflection can be linked into one program. Both
versions of a function write the same bytes, although this formally violates the
one-definition rule.

## 9. Reading a type

### 9.1 Backends

| Backend | Selected when | How it reads members |
|---|---|---|
| Reflection engine | GCC 16 or newer, `-std=c++26 -freflection` | `std::meta`, plus the analyses of section 10 |
| Binding packs | GCC 16 or newer, `-std=c++26` without reflection | `auto& [...p] = t;` (P1061), no analyses |
| Legacy | everything else | C++17: counts the members, then a generated ladder of structured bindings |

`reflection/backend.h` selects one from feature-test macros.
`cista::active_reflection_backend` and the macro `CISTA_BACKEND` name it. Clang also
offers packs, as an extension in older modes, but using them would change the
backend of existing Clang users.

### 9.2 Classification

Replacing structured bindings by a plain list of data members would drop base-class
members silently. The engine therefore classifies a type first. The first match
wins:

1. **User overload** for any customisation point: it is called, and nothing is
   assumed about the type.
2. **`cista_members()`**: the members are what that function returns. The analyses
   use the types in the returned tuple.
3. **Cista container**: its own functions, and its container model (10.2).
4. **Scalar, pointer, union, C array**: handled directly, arrays element by element.
5. **`reflect` type**: direct bases, then all members.
6. **Plain aggregate**: an aggregate that is a standard-layout type (section 3). It is
   read by the rule of structured bindings, which is that all data members belong to
   one class of the hierarchy.
7. **Anything else**: a compile error.

### 9.3 Type model

`reflection/type_model.h` holds the member and layout queries on `std::meta`. As
constants per type, it provides the serialized subobjects (`fields_v`), bit-fields,
skipped members, padding ranges, and the bytes that members share through tail
padding or `[[no_unique_address]]`.

Several properties of GCC 16 shape this code. Keep them in mind when you change it:

- **Queries are slow.** Asking for members and annotations costs the most, so each type is
  scanned once (`type_scan_v`). Calls of `consteval` functions are not cached, so
  everything used per member is a variable template.
- **Both sides of `if constexpr (a && b)` are instantiated**, even if `a` is false. An
  expensive `b` belongs in a nested `if constexpr`.
- **Local classes are confused.** The mangled name of a member reflection leaves out the
  function that encloses a local class
  ([GCC PR 127002](https://gcc.gnu.org/bugzilla/show_bug.cgi?id=127002), open on
  2026-12-24). Two function-local classes of the same name and shape have two effects:
  - `std::define_static_array` returns the array of the first class for the second.
    `detail::static_array` replaces it, and a regression test covers the case.
  - Two instances of a template that takes only the member get the same symbol, which
    the assembler rejects. Such a template must also take the class as a type parameter,
    as `shared_bytes_v<T, M>` does.
- **Constant evaluation has a step budget.** An array is analysed once for its element
  type. Padding lists with more than 256 possible entries are built at run time.
- **A lambda that captures reflections** can only be called during constant evaluation.
  Reach them through a variable template instead.
- **`std::array<std::meta::info, 0>` has no usable `operator[]`.** Types without members
  need a guard.
- **Annotation values cannot point to a string literal.** Such an annotation compiles, but
  reading it back fails. Point to a named array, or use `std::define_static_string`.
- **`identifier_of` throws for unnamed members.** Ask `has_identifier` first.
- **`__has_include(<meta>)` is true even in C++17**, so it cannot detect reflection.
  `backend.h` uses the feature-test macros.

### 9.4 Type hash

Every type is described as a list of steps, with one rule per container
(`type_hash_rule`). One function reads the steps, during constant evaluation and at
run time. No instance of the type is created, so types without a default constructor
work. Only a user `type_hash` overload in the type graph still needs instances.

Clang always evaluates the steps at run time, once per type. It instantiates a
`constexpr` function as soon as it is named, GCC only when it is called. A large type
graph would therefore hit a compiler limit with Clang, where GCC can give up and fall back
to run time.

`static_type_hash` is separate code (`type_hash/static_type_hash.h`), because it combines
the same facts in another order. Both take the members from
`type_hash/hashed_members.h`.

## 10. Engine

None of this needs configuration, and none of it changes an output byte, as long as
user functions follow section 8.2.

### 10.1 Overload detection

The engine may only skip work that Cista's own functions would do. It asks the
compiler which function a call would pick (`engine/overload_query.h`), in a namespace
that adds one candidate: a twin of the generic function, which differs from it only in
being constrained.

| The call picks | It is |
|---|---|
| the twin | Cista's generic function: the twin is preferred to it, and to nothing else |
| a function that returns `detail::cista_overload<T>` | probably Cista's overload for the container `T`: see below |
| anything else, or it is ambiguous | a user function |

So the return type of a user function does not matter for your own types. If a call
returns `cista_overload<T>`, it is asked a second time, now with twins of Cista's
container overloads. Only if it picks one of them, it is Cista's: a user function for
`vector<my_type>`, or for `pair<my_type, V>` with any `V`, is more specialised than the
twin. A container without a twin counts as a user function, so that nothing is
skipped, and `container_model_test.cc` fails.

Overloads for enums, for a non-const pointer, for one context type only, for
`serialization_context<Target, Mode>&` and with constraints are detected, too.

Cista's generic functions return `detail::generic_tag<T>` in reflection builds, so
that a specialization that returns `void` does not compile instead of being left out.
Without reflection nothing asks, and both types are `void`: code that declares the
generic functions with `void` keeps working there.

**`type_hash` overloads** are found in another way, in every build, because `type_hash`
has to return the hash. Cista's own function takes the map of visited types as a template
parameter. Two probe functions, which are declared but never defined, take a map type of
their own:

- The first takes the object as `T const volatile&`. A user overload fits the object
  better and the probe fits the map better, so the call is ambiguous if there is one.
- The second finds overloads that take the object by value. It takes an `any_type`, which
  every type converts to.

If only the probe fits, no user overload exists and the hash can be a constant.

**Types that nothing can load** are found in every build, too, C++17 included
(`can_be_loaded`). For a class that Cista cannot read, it asks for each function whether
anything but the generic one fits. It uses twins without constraints: if only the generic
function fits, it and its twin fit equally well, and the call is ambiguous.

Loading does not know how a buffer was written. So the question for `serialize` is asked
for all targets of Cista (`buf<byte_buf>`, `file`, `buf<mmap>`) and three modes: the
flags of the mode for loading that saving has, too, then `NONE`, then the mode for
loading. The order matters for a function that returns `auto`, because the question
compiles its body: flags that only loading has come last, and only if nothing else fits.
If there is a function for loading, nothing asks for `serialize` at all.
The same questions decide whether Cista loads the value of a `strong`
(`visits_strong_value`): only if they find no function for the `strong` type itself.

### 10.2 Container model

`engine/container_model.h` describes every container once: where it keeps its
children, their types, the numbers it converts itself, and its pointer.

| Storage | Containers |
|---|---|
| `object`: children inside, all alive | `array`, `pair`, `tuple`, `strong`, `bitset`, `bitvec`, `chrono` types |
| `tagged`: children inside, a tag says which one is alive | `optional`, `variant` |
| `block`: children in a block behind a pointer | `vector`, `unique_ptr`, hash maps and sets |
| `other`: never skipped as a whole | strings, `mutable_fws_multimap` |

All analyses derive their answer from this description. Containers built on
`cista_members()`, such as `nvec` and `vecvec`, need no entry.

### 10.3 Analyses

**Verbatim when saving.** A type is verbatim if its serialized bytes are its memory
bytes: numbers and enums without endian conversion, unions, and everything composed
only of those. Children are always written as part of their parent's block
copy, so a verbatim child is already complete and is not visited. A `vector` of
verbatim elements is saved with one copy.

**Verbatim when loading.** A type is verbatim if loading it would convert, check and
visit nothing. The check of the parent already covers its memory. A `vector` of such
elements is loaded with one bounds check, whatever its size. `optional` and `variant`
are never verbatim here, because their tag has to be checked. The same is true for
`bool`, which has to be 0 or 1, and for types with a `cista_is_consistent()`, unless the
mode is `UNCHECKED`.

**Pointer elision.** The serialization context records where objects were written, so
that raw pointers and `offset_ptr` can be resolved later. A search through the type
graph decides whether such a pointer can be reached from the root. If not, the
recording and its tables are compiled out (`TrackPointers` is `false`).

**Check elision.** Members and elements lie inside an object that has just been
checked, so they get no bounds and alignment check of their own. Pointers read from
the buffer are always checked. There is no elision for types with user overloads or with
a `cista_members()` of yours, which could refer to any address.

**Second pass.** It finds objects that changed after they were checked: in a crafted
buffer, two objects can share memory, and converting one in place then changes the
other. With `DEEP_CHECK`, it also follows non-owning pointers. Without `DEEP_CHECK`, it
only runs if the first pass has converted something. It is compiled out if loading
converts nothing in place and, with `DEEP_CHECK`, no non-owning pointer is reachable. It
therefore stays for `cista::raw` containers, whose pointers are converted, and for
containers with `SERIALIZE_BIG_ENDIAN`, but it does not run if the first pass finds the
memory blocks in the usual order (section 10.4). If the first pass converts something, a
container that is not consistent is only rejected in the second one.

**Deeply nested data.** Loading descends into 32 nested containers. What lies deeper is
put into a queue, and so are the targets of non-owning pointers. A crafted buffer cannot
use up the stack.

To visit each object once, `DEEP_CHECK` remembers pairs of an address and a type. In every
build, the type is identified by the address of a variable (`type_id_v<T>`), not by its
type hash, which is cheaper and cannot collide.

The first objects go to a `std::set`, which needs no memory for a buffer without such
pointers. If there are many objects of a type, each address where one can be gets a bit
(`engine/visited_objects.h`). The memory for these bits has to be cleared, so they are only
used once the set has cost as much time as that. A hash table would be simpler, but whoever
makes a buffer could choose addresses that collide. Addresses outside of the buffer, which
are possible with `UNCHECKED`, always go to the set. This works in every build.
`CISTA_NO_VISITED_BITS` turns the bits off.

The second pass is a function of its own (`deserialize_again`): most buffers do not need it,
and its state must not take registers from the first pass.

**Bitwise equality.** `cista::equal_to` uses one `memcmp` for types without padding
whose leaves are all integers or enums without a user `operator==`. A vector or an array of
such a type is compared with one `memcmp`, too. For integers, this works in every build.

**One walk.** Pointer elision, the second pass and most of section 10.4 depend on what
there is among all the types below the root. One walk through the type graph for saving
and one for loading collect these facts (`graph_facts`), because a walk costs more compile
time than the questions.

**Switches.** `CISTA_NO_VERBATIM` turns off both verbatim analyses,
`CISTA_NO_CHECK_ELISION` check elision and the checks of many bools at once (section 10.5),
and `CISTA_NO_PTR_ELISION` pointer elision and the removal of the second pass. Bitwise equality has no switch.

**What each analysis contributes.** Instructions per operation at `-O2`, measured with
these switches on 2026-12-31. The techniques of section 10.4 were on. The bytes are the
same in every column.

| Workload | | Engine | No verbatim | No pointer elision | No check elision | All off |
|---|---|---:|---:|---:|---:|---:|
| `pods` | save | 3.7 M | 20.0 M | 3.7 M | 3.7 M | 26.0 M |
| `pods-big-endian` | save | 9.5 M | 68.0 M | 9.5 M | 9.5 M | 108.0 M |
| | load | 9.5 M | 54.0 M | 9.5 M | 9.5 M | 254.0 M |
| `recs` | save | 38.1 M | 54.9 M | 38.1 M | 38.1 M | 54.9 M |
| | load | 8.9 M | 8.9 M | 8.9 M | 8.9 M | 23.1 M |
| `recs-raw` | load | 24.8 M | 24.8 M | 24.8 M | 35.4 M | 68.0 M |
| `forest` | save | 26.7 M | 26.7 M | 33.6 M | 26.7 M | 33.6 M |
| | load | 7.5 M | 7.5 M | 7.5 M | 7.5 M | 17.5 M |
| `forest-deep-check` | load | 7.5 M | 7.5 M | 26.0 M | 7.5 M | 98.5 M |
| `msg` | save | 111 | 111 | 236 | 111 | 236 |
| `indexed-pods` | save | 0.9 M | 5.0 M | 11.5 M | 0.9 M | 11.5 M |
| | load | 290 | 306 | 295 | 290 | 4.5 M |

When loading, the analyses overlap: often each of them alone is enough for the compiler
to remove a loop. So turning off one often costs nothing, but turning off all of them
more than doubles the instructions of every load in this table.

### 10.4 Working with the memory

The analyses save instructions. With large data, most of the time goes into waiting for
the memory, and the following techniques reduce that. They rely on the analyses, so only
the engine has them. The output does not change. If a function of yours saves or loads
any of the types, direct saving, prediction and the single pass are off for the whole
object.

**Saving directly to memory** (`engine/memory_target.h`). A `cista::buf` checks its size
for every write, and sets new bytes to 0 before it copies to them. If it holds a
`byte_buf` or a `cista::buffer`, the engine writes behind its end instead, as far as the
capacity goes, and sets the new size once.

- A new buffer gets its memory at once, in the right size: a first pass over the data
  counts the bytes. A buffer that has memory already grows geometrically.
- Elements that need offsets are copied one by one, each just before its offsets are
  set. So it is still in the L1 cache.
- `std::vector` has no function that adds elements without setting them. The engine sets
  its private pointer to the end, through reflection. It tries this at compile time with
  the standard library in use. If that fails, and in the debug modes of libstdc++,
  everything is written as in the other builds.

**Mapped files.** In a new mapping, the system has to prepare each page at its first use, and
a mapping that grows has to be made again. If a `cista::buf<cista::mmap>` has no unused space,
the engine therefore writes to the file, as for a `cista::file` (section 10.5), and maps it
once at the end. Both show the same bytes, because the system keeps them only once. If the
disk is full, `serialize()` throws, and the file has the same content as before. Writing to
the mapping would end the program with a signal. If there is unused space, from `reserve()`
or from saving before, its pages may already be there, so the engine writes to the mapping.
For a new file, it is faster not to call `reserve()`. There is no such way on Windows.

**Loading scattered blocks ahead** (`engine/prefetch.h`). After sorting, for example, the
blocks that the elements of a vector own are anywhere in memory, and the processor cannot
know which one is next. So the blocks of the next 16 elements are loaded together. This
would only cost time for blocks in order, so two samples per 16 elements decide.

If the elements in such a block own blocks, too (a vector of structs with a vector of
strings each), the engine also looks into the block of the element that comes 6 elements
later, and loads what its first 16 elements own. Here, one sample per 64 elements decides.
It asks for more: the inner blocks must also be far from the vector that they belong to.
If they are close to it, another loop over a few elements takes longer than it saves. A
`unique_ptr` has only one element, so this does not apply to it. Nothing is read that
`serialize()` does not read anyway: no skipped members, and no containers that a function of
yours saves.

`CISTA_NO_PREFETCH` also turns off something that is only for builds without reflection and
with GCC: loading a vector of structs of 64 to 256 bytes tells the processor about the element
that comes 512 bytes later. Otherwise, the code of GCC can wait for each of them.

**Predicting where the blocks are** (`engine/predict.h`). `serialize()` writes the memory
blocks one after the other, in the order in which `deserialize()` visits them. So the
loader knows where each block has to start. If every pointer agrees and no block ends
behind the buffer, then all blocks are in the buffer and aligned, and no two overlap.
These two comparisons per block replace the usual checks. If anything is different,
loading starts again with the usual checks: they decide if the data are valid. They are in
a function of their own, and the code that leads to them is marked as `[[unlikely]]`. This
keeps the code for the usual case short, which matters most for small data: they load in a
few nanoseconds. There is no prediction if loading changes the buffer (`cista::raw`,
`SERIALIZE_BIG_ENDIAN`), because it could not start again, and none with `DEEP_CHECK` if
there are non-owning pointers.

**One pass instead of two** (`ordered_context` in `serialization.h`). If loading converts
something in place, the first pass finds out if the blocks are in the same order as
above. Then no two objects share memory, no conversion can have changed another object,
and the second pass is left out. It stays with `DEEP_CHECK`, for data that are nested more
than 32 levels deep, and for types with a `cista_members()` or `cista_is_consistent()` of
yours, which could look at objects that have not been converted yet.

**Converting whole structs** (`engine/byte_order.h`). With `SERIALIZE_BIG_ENDIAN`, a struct
of numbers has the same bytes in another order, and this order is known at compile time.
So one instruction converts 32 bytes, whatever members they belong to. The same
instruction can write zeros, so it also clears the padding for `ZERO_PADDING`, alone or
together with the other byte order. Then saving a vector of padded structs takes as long as
copying it. This needs an x86-64 processor with AVX2. The program checks that at run time,
so the build needs no flags.

**Switches.** `CISTA_NO_DIRECT_SAVE`, `CISTA_NO_PREFETCH`, `CISTA_NO_PREDICTION`,
`CISTA_NO_BLOCK_ORDER` and `CISTA_NO_BYTE_PERMUTATION` turn off one technique each, in the
order of this section.

**What each technique contributes.** Time per operation at `-O2` with one technique turned
off, measured with these switches on 2026-12-31. An empty cell means no difference above
the noise.

| Workload | | Engine | No direct saving | No loading ahead | No prediction | No single pass | No whole structs | All off |
|---|---|---:|---:|---:|---:|---:|---:|---:|
| `pods-big-endian` | save | 4.34 ms | 12.7 ms |  |  |  | 5.31 ms | 12.7 ms |
| `pods-big-endian` | load | 2.66 ms |  |  |  |  | 3.00 ms | 3.01 ms |
| `recs` | save | 3.48 ms | 5.55 ms |  |  |  |  | 5.42 ms |
| `recs-new-buffer` | save | 6.32 ms | 28.4 ms |  |  |  |  | 27.7 ms |
| `recs-raw` | save | 3.51 ms | 5.53 ms |  |  |  |  | 5.41 ms |
| `recs-raw` | load | 1.00 ms |  |  |  | 1.87 ms |  | 1.89 ms |
| `forest` | save | 1.47 ms | 2.73 ms |  |  |  |  | 2.61 ms |
| `forest` | load | 0.27 ms |  |  | 0.45 ms |  |  | 0.45 ms |
| `msg` | save | 4.7 ns | 9.3 ns |  |  |  |  | 8.9 ns |
| `msg-new-buffer` | save | 14 ns | 28 ns |  |  |  |  | 28 ns |
| `strings` | save | 0.85 ms | 1.28 ms |  |  |  |  | 1.26 ms |
| `strings` | load | 0.14 ms |  |  | 0.26 ms |  |  | 0.26 ms |
| `strings-shuffled` | save | 2.54 ms | 3.65 ms | 3.18 ms |  |  |  | 5.16 ms |
| `strings-shuffled` | load | 0.61 ms |  |  | 0.70 ms |  |  | 0.69 ms |
| `deep-nesting` | save | 0.49 ms | 0.96 ms |  |  |  |  | 0.94 ms |
| `deep-nesting` | load | 0.11 ms |  |  | 0.17 ms |  |  | 0.16 ms |
| `raw-pointers` | save | 1.42 ms | 2.21 ms |  |  |  |  | 2.19 ms |
| `raw-pointers` | load | 0.32 ms |  |  | 0.44 ms |  |  | 0.44 ms |
| `hash-map-strings` | save | 0.48 ms | 0.66 ms |  |  |  |  | 0.71 ms |
| `hash-map-strings` | load | 0.23 ms |  |  | 0.33 ms |  |  | 0.33 ms |
| `ints-big-endian` | save | 0.89 ms | 2.62 ms |  |  |  | 1.61 ms | 2.62 ms |
| `ints-big-endian` | load | 0.64 ms |  |  |  |  | 1.30 ms | 1.31 ms |
| `wide-strings` | save | 0.60 ms | 0.84 ms |  |  |  |  | 0.86 ms |
| `wide-strings` | load | 0.06 ms |  |  | 0.13 ms |  |  | 0.13 ms |

### 10.5 Faster in every build

Type hashes are constants or computed once. `buf::write` appends without zero-filling
first, if the data has at least 256 bytes and the buffer has an `insert` like that of
`std::vector`. Other buffers, such as
`cista::mmap`, are still resized first and then written. The header of a vector or
string is one write, except that the members of a vector's header are stored one by one
in a `cista::buf`, after one bounds check: a copy of the whole header would have to wait
for the stores that assemble it. Endianness is converted in blocks of 64 elements for vectors of
numbers and wide strings. Counting members takes a logarithmic number of steps, and wide
structs are read without building tuples.

The nodes of an `rtree` can still hold entries that have been deleted, which must not
reach the buffer. With integers as entries, and without `SERIALIZE_BIG_ENDIAN` or
`ZERO_PADDING`, the vector saves blocks of 1 MiB of node copies in which these entries
are cleared. In the other cases, it writes all nodes as they are, and each node then
writes what differs, with cleared entries in blocks.

**Files** (`targets/file.h`). `serialize()` writes an object first and sets the offsets in it
later. In a `FILE`, each step back costs several system calls. So `serialize()` works on
blocks of 256 kB in memory, the ones that were used last. At first, there are 4 of them
(1 MB). If a block has to be read from the file again, 4 are not enough, and their number
doubles, up to 16 (4 MB), however large the file is. This needs a regular file that is not
open in append mode, and there is no such cache on Windows.

- Arrays of 128 kB or more that are complete, such as numbers, go directly to the file.
- If the elements of such an array have offsets that are set later, the array is not written
  at first. When the first offset in a block is set, this block is copied from the object.
  Otherwise, it would have to be written, read and written again. What is left of the array
  is written after its last element. So the object must not change while it is saved, not
  even by a function of yours.
- Both `memcpy()` and the system need 3 to 8 times as long if the target is 1 to 31 bytes
  ahead of the source modulo 4096. In a file this is common: the array of a vector starts at
  byte 24, and in memory 16 bytes behind the start of a page. The data of a block start where
  this cannot happen, and an array that is written directly goes through a buffer of 128 kB in
  this case.

**Large blocks.** They are copied in parts of 1 MB. For more than some MB, `memcpy()` of
glibc bypasses the caches. This can take three times as long if the target is less than
700 bytes ahead of the source modulo 4096, and here it usually is. From 4 MB on, a
`cista::buf`, a `cista::buffer`, vectors and hash tables ask Linux for pages of 2 MB
(`huge_pages.h`): with pages of 4 kB, the page faults of new memory take longer than writing
the data. A vector that grows to 20 million numbers takes 43 instead of 203 ms.

**Hash tables.** Saving and loading read eight control bytes at a time
(`engine/ctrl_bytes.h`).

- **A copy** takes over every entry in its slot, without hashing it. Plain entries are
  copied as one block. There are two exceptions, where the entries are inserted one by one:
  if there are deleted slots or the table is larger than a new one, because all slots are
  saved, and if the table has been loaded. Pointers are hashed by their address, so a loaded
  table does not find them any more, but its copy does.
- **Deleted slots** cannot always be used for other entries. If a table has no free slots
  left, it doubles its size. From 4 MB on, if at most 5 of 8 slots are in use, it makes the
  deleted ones free instead, and moves entries to where they would be in a new table. This
  needs no other memory. Smaller tables still grow: they fit into the cache of the CPU, and
  there, a table with more free slots is faster. To save such a table with as few bytes as
  possible, save a copy of it.

**`rtree`.** With two dimensions of `float`, a rectangle has 16 bytes, so one SSE instruction
compares it completely (`engine/rect_filter.h`). This is for x86-64 only. All other trees compare
number by number.

- **Searching** tests up to 64 entries of a node, collects the result in a mask, and then visits
  the hits in their order. A search can stop early, so the first entry of a leaf is tested alone,
  and those of a branch up to the first hit. Nodes with less than 64 entries are searched one
  entry after the other.
- **Inserting** looks for the entry whose area grows least, four at a time and without branches.
- The results are the same as without SSE, also for NaN, and so are the trees.

**Strings.** A short string does not store its size: `size()` looks for the first 0, in two
steps of eight bytes (little endian, characters of one byte). `==` of two short strings first
compares their 16 bytes. If these are different, it compares the texts, because the bytes
behind the end can be anything. `cista::equal_to`, which the hash tables use, compares strings
of the same one-byte characters with `memcmp`.

**Bits.** `bitset::for_each_set_bit` goes from one set bit to the next, like `bitvec` does.
Without `-mpopcnt`, GCC calls a function of its library to count bits, so `popcount` does it
with a few shifts and additions there.

**Vectors of bools.** When loading, every `bool` has to be 0 or 1. For a `vector<bool>`, this is
checked with 32 elements at a time. If a function of yours loads a `bool` or visits the elements,
each one is loaded by itself.

**Vectors.** `erase(pos)` moves the elements behind `pos` by one, as `std::vector` does, instead
of swapping each with the next one. For types that can be copied as bytes, this is one
`memmove`.

**Non-owning pointers** (`engine/pointer_table.h`). In a buffer, they are resolved after
everything else has been saved. Then the number of objects is known, so the table that
finds them gets its final size at once. And the next pointers are known, so their places
in the table are loaded into the cache ahead.

In a file, this holds for the first 2^20 pointers. They need 16 MB of memory; without a
limit, a graph with many pointers could need more memory than its file is large. All
further pointers are looked up at once if their object has already been saved. This is also
how it works for a file that is open for writing only and for targets of yours, because
there it can take long to change bytes that were written before.

**Pointers into indexed vectors** (`engine/range_table.h`) cannot wait: if an element is saved
a second time later, the first copy counts. The elements are not saved one by one, so the
pointer is found by the memory of its vector. As long as the vectors come in ascending order of
their addresses, they are in one sorted array. All others are collected in small sorted arrays,
which are merged from time to time. Searching an array needs far fewer cache lines than the
`std::map` that was used before, and no branch depends on the addresses.

`CISTA_COLD` keeps the functions that only throw out of line. The functions that save and
load a single value are forced inline (`CISTA_FORCE_INLINE`), as in Cista++ `master`;
`CISTA_NO_FORCE_INLINE` turns that off. In structs with more than 16 members, each type
of member has one ordinary function instead: forced inlining would make them 2 to 4
times as slow to compile. `buf::write` only appends without zero-filling from 256 bytes
on, because the call costs more than it saves for less.

The code for rare cases must not get into these functions: then the compiler has to keep in
memory what it could keep in registers, which makes the usual case up to 26% slower at
`-O3`. What is inlined depends on the size of all functions involved, so changes in a
container can have this effect, too. Therefore, inserting into the table for pointers that
do not wait is out of line, and the tasks of deeply nested data are only started if there
are any.

## 11. Performance

Measured on 2027-01-02 at commit `4070bc2` on an AMD Ryzen 7 7840HS with GCC 16.2, against
the baseline in C++17, at `-O2`. The builds ran in turn, in 11 rounds of two runs each, and
the best time counts. Saving goes to a buffer that is used again, except for the workloads
whose names end in `-new-buffer` and `-file`.

Cista++ `master` has become much faster, too, since the baseline, partly because it has
adopted optimizations of this work. The column "Cista++ master" is this improved version,
commit
[`b42da7b`](https://github.com/felixguendling/cista/commit/b42da7b39f1a1afdaf2beb584691ec2d4a45b951)
(2026-12-30 20:52:22 UTC), which is merged into this version.

The [performance report](cpp26-performance-report.md) is from the same measurements. It
compares with the improved Cista++ `master` and has more details: instructions per
workload, times at `-O3`, the containers in memory, a comparison with the version before
(`b8bcb1e`), compile time at `-O0` and with Clang, and the method.

### 11.1 Run time

Geometric mean and median of the speedup in wall time against the baseline, and the mean
against the improved Cista++ `master`, in parentheses without the two `msg-version`
workloads. The load columns leave out `pods` and `indexed-pods`, whose constant-time load
would dominate them, and the save columns the two workloads that save to a file. All of
them leave out the nine newer workloads, which have a table of their own below.

| Build | Save: mean, median | Load: mean, median | Save, against improved Cista++ master | Load, against improved Cista++ master |
|---|---:|---:|---:|---:|
| Original Cista++ master (`4d94489`, the baseline), C++17 | 1.0×, 1.0× | 1.0×, 1.0× | 0.48× (0.45×) | 0.13× (0.10×) |
| Improved Cista++ master (`b42da7b`), C++17 | 2.1×, 1.6× | 7.8×, 9.6× | 1.0× | 1.0× |
| C++17 | 4.1×, 2.9× | 12×, 15× | 2.0× (1.5×) | 1.6× (1.2×) |
| C++26, binding packs | 4.0×, 2.9× | 12×, 16× | 1.9× (1.5×) | 1.6× (1.2×) |
| C++26, reflection engine | 7.2×, 5.7× | 20×, 27× | 3.4× (2.7×) | 2.6× (2.0×) |

Per workload: the time of the baseline, and the speedup.

| Workload | Save: baseline | Cista++ master | C++17 | Engine | Load: baseline | Cista++ master | C++17 | Engine |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| `pods`: 2 M plain structs | 47.3 ms | 3.1× | 10.5× | 10.5× | 86.3 ms | constant | constant | constant |
| `pods-big-endian` | 46.1 ms | 2.0× | 3.6× | 10.4× | 74.5 ms | 23.9× | 24.3× | 27.5× |
| `recs`: 300 k structs with string and vector | 16.7 ms | 1.6× | 2.9× | 4.7× | 30.4 ms | 32.6× | 30.4× | 37.8× |
| `recs-new-buffer`: the same, a new buffer each time | 36.1 ms | 1.2× | 1.2× | 5.5× |  |  |  |  |
| `recs-raw`: the same with `cista::raw` | 16.3 ms | 1.6× | 2.9× | 4.5× | 30.2 ms | 14.2× | 13.5× | 28.1× |
| `recs-file`: 30 k of them, saved to a file | 1392 ms | 2.8× | 931× | 947× |  |  |  |  |
| `forest`: 500 k `unique_ptr` | 26.3 ms | 6.6× | 7.7× | 17.3× | 15.4 ms | 18.0× | 19.8× | 55.9× |
| `forest-deep-check` | 26.0 ms | 6.4× | 7.4× | 17.2× | 28.1 ms | 15.6× | 17.3× | 103× |
| `msg`: one small message | 28 ns | 2.4× | 2.8× | 6.3× | 69 ns | 3.1× | 3.3× | 3.4× |
| `msg-new-buffer` | 51 ns | 1.6× | 1.7× | 3.2× |  |  |  |  |
| `msg-version` | 484 ns | 1.1× | 36.2× | 80.8× | 538 ns | 1.2× | 25.5× | 26.1× |
| `msg-version-integrity` | 512 ns | 1.2× | 20.7× | 32.2× | 601 ns | 1.3× | 19.1× | 19.5× |
| `msg-static-version` | 33 ns | 2.3× | 2.6× | 5.8× | 74 ns | 3.3× | 3.5× | 3.6× |
| `strings`: 300 k | 2.45 ms | 1.6× | 2.1× | 2.8× | 4.69 ms | 9.5× | 10.3× | 28.2× |
| `strings-shuffled`: characters scattered in memory | 7.42 ms | 1.4× | 1.5× | 2.6× | 5.19 ms | 5.5× | 5.4× | 7.8× |
| `deep-nesting`: vectors in 3 levels | 1.62 ms | 1.6× | 1.7× | 2.9× | 4.38 ms | 18.1× | 20.2× | 37.4× |
| `raw-pointers`: 100 k graph nodes | 6.71 ms | 1.4× | 3.1× | 4.5× | 6.84 ms | 9.7× | 11.4× | 20.6× |
| `hash-map`: 200 k plain entries | 1.34 ms | 5.0× | 9.8× | 9.1× | 4.22 ms | 27.9× | 133× | 125× |
| `hash-map-strings`: 100 k string keys | 1.43 ms | 1.4× | 1.8× | 2.6× | 2.33 ms | 5.0× | 5.8× | 9.4× |
| `indexed-pods`: 500 k `cista::indexed` | 29.5 ms | 6.6× | 22.0× | 31.5× | 20.5 ms | constant | constant | constant |
| `ints-big-endian`: 5 M integers | 7.45 ms | 1.2× | 2.5× | 7.7× | 3.54 ms | 2.6× | 2.6× | 6.3× |
| `wide-strings`: 100 k UTF-16 strings | 2.77 ms | 3.1× | 3.2× | 4.4× | 3.95 ms | 17.4× | 19.1× | 63.9× |
| `rtree`: 500 k integers, a third deleted | 4.88 ms | 1.4× | 2.6× | 2.8× | 0.56 ms | 4.1× | 4.5× | 4.2× |
| `rtree-file`: 50 k, saved to a file | 194 ms | 446× | 450× | 466× |  |  |  |  |

The newer workloads, for cases that no benchmark covered before:

| Workload | Save: baseline | Cista++ master | C++17 | Engine | Load: baseline | Cista++ master | C++17 | Engine |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| `recs-mmap`: 30 k structs, saved to a mapped file | 10.7 ms | 1.0× | 5.9× | 7.2× |  |  |  |  |
| `nested-strings`: 60 k vectors of 4 strings, characters scattered | 10.5 ms | 1.3× | 1.4× | 5.7× | 6.35 ms | 9.6× | 10.2× | 17.2× |
| `nested-strings-shuffled`: the vectors, too | 12.8 ms | 1.3× | 1.4× | 3.2× | 6.46 ms | 10.2× | 10.7× | 17.5× |
| `raw-pointers-deep-check`: 100 k graph nodes | 5.31 ms | 1.3× | 2.4× | 3.6× | 216 ms | 4.9× | 65.9× | 70.5× |
| `one-pointer-deep-check`: 4 M integers, one pointer | 5.98 ms | 1.0× | 3.5× | 3.5× | 2,415 ns | constant | constant | constant |
| `indexed-vectors`: 300 k pointers into 30 k vectors | 38.6 ms | 1.1× | 4.9× | 4.5× | 7.98 ms | 23.6× | 23.5× | 49.3× |
| `indexed-vectors-in-turns` | 17.5 ms | 1.2× | 2.6× | 3.1× | 7.29 ms | 16.7× | 17.0× | 30.8× |
| `bools`: 4 M | 2.66 ms | 25.7× | 22.9× | 37.8× | 2.44 ms | 1.0× | 46.3× | 46.8× |

- Loading `pods` and `indexed-pods` takes about 300 ns or less, whatever the size, and
  `one-pointer-deep-check` about 1 µs.
- The averages have hardly changed since `b8bcb1e`. The gains since then are in the newer
  workloads and in the containers. Over Cista++ `master` in C++17, for example, a hash map is
  copied 60× and an `rtree` searched 3.2× as fast (section 6 of the report).
- `padded-zero-padding` is not in the table, because the baseline has no `ZERO_PADDING`. It is
  saved 2.3× as fast as with Cista++ `master` in C++17, and 5.9× with the engine.
- The two `msg-version` workloads gain most over Cista++ `master`, because their type hash
  is no longer computed for every message.
- The baseline uses another hash function (FNV1A). This is part of the gain of
  `msg-version-integrity`, `hash-map` and `hash-map-strings`.
- Loading `recs` in C++17 takes about as long as with Cista++ `master`: 1.00 and 0.93 ms at
  `-O2`, 0.84 and 0.87 ms at `-O3`. Where the compiler puts the code changes this by more
  than 10%.
- Treat differences below about 10% as noise. Instruction counts are stable: the ones of
  the engine are in `tools/bench/results-engine.txt`.

### 11.2 Compile time

One file that saves and loads 30 structs with 50 to 80 members each, at `-O2`:

| Build | CPU time | Peak memory | Compiler instructions | Code size |
|---|---:|---:|---:|---:|
| Original Cista++ master (`4d94489`, the baseline), C++17 | 29.0 s | 3,347 MB | 212.7 G | 184 kB |
| Improved Cista++ master (`b42da7b`), C++17 | 13.4 s | 670 MB | 115.1 G | 359 kB |
| C++17 | 4.8 s | 519 MB | 35.5 G | 98 kB |
| C++26, binding packs | 4.8 s | 479 MB | 32.8 G | 94 kB |
| C++26, reflection engine | 5.0 s | 447 MB | 37.9 G | 94 kB |

A file that only computes the type hashes of these structs takes 1.3 s in C++17 and
2.3 s with the engine, against 8.0 s with the baseline and 2.7 s with Cista++ `master`.
Including the header takes about twice as long in C++26 (1.4 to 1.7 s) as in C++17 (0.8 s),
mostly because of larger standard headers. The same is true of the baseline.

### 11.3 Reproducing

`tools/bench/runtime.cc` holds the workloads. Compile it against the headers to
compare, then check the results with `tools/bench/compare.py`:

```sh
tmp=$(mktemp -d)
git archive 4d94489 include | tar x -C "$tmp"
g++-16 -std=c++17 -O2 -DNDEBUG -I"$tmp/include" tools/bench/runtime.cc -o "$tmp/baseline"
g++-16 -std=c++26 -freflection -O2 -DNDEBUG -Iinclude tools/bench/runtime.cc -o "$tmp/engine"
for x in baseline engine; do taskset -c 6 "$tmp/$x" --runs 3 > "$tmp/$x.txt"; done
python3 tools/bench/compare.py --baseline "$tmp/baseline.txt" "$tmp/engine.txt"
```

`compare.py` fails if output bytes differ, or if a workload executes over 5% more
instructions than the baseline. Counting them needs `perf_event_open`, which most
virtual machines do not offer. There, run every benchmark program through
`tools/bench/count_instructions.py`, which counts with callgrind; the CI job does so.
Or pass `--allow-missing-counts`: only the bytes are compared then.

To find out if a change makes something slower, compare it with the version before, not with
an older Cista. Build both with the same `runtime.cc` (new workloads can change how GCC
inlines the others), and allow less: `--tolerance 0.01 --slack 2`. Two runs of the same
program differ by less than 0.3%.

`tools/bench/containers.cc` measures the containers in memory, without saving or loading:
hash tables, strings, vectors, bit sets and the `rtree`. It prints the same columns, so
`compare.py` can check it, too:

```sh
g++-16 -std=c++17 -O2 -DNDEBUG -Iinclude tools/bench/containers.cc -o "$tmp/containers"
taskset -c 6 "$tmp/containers" > "$tmp/containers.txt"
python3 tools/bench/compare.py --baseline tools/bench/baseline-containers-cxx17.txt \
  "$tmp/containers.txt"
```

`rtree search-first` and `search-first-of-all` report `SLOWER` there. They execute more
instructions, but do not take longer.

The CMake targets are `cista-bench-runtime` and `cista-bench-containers`, with `-26` for
C++26.

`tools/bench/wide_structs.py` measures compile time. Its default is `-O0`, and
`--perf` needs the `perf` tool. The four rows of the table in section 11.2:

```sh
ws() { python3 tools/bench/wide_structs.py --cxx g++-16 --opt=-O2 --perf "$@"; }
ws --std c++17 --include "$tmp/include"  # baseline
ws --std c++17
ws --std c++26                           # binding packs
ws --std c++26 --flags=-freflection      # reflection engine
```

`--op type_hash` compiles only the type hashes, and `--op headers` only the header.

## 12. Tests

| Test | What it proves |
|---|---|
| `golden_test.cc`, `test/golden/` | About 100 types: every backend reproduces the hashes and bytes that older versions wrote (`1d45f71` for FNV1A, `0da1e72` for WYHASH, `9a05032` for big-endian buffers with floats or enums; C++17, GCC), and loads them with all checks on. The baseline reproduces them, too, except for `bitvec`, floats and enums in big-endian buffers (section 8.1). Compilers other than GCC check only the buffers without a type hash, because some type hashes differ between compilers (section 13) |
| `cpp26_reflection_test.cc` | Types that only C++26 accepts, pinned hashes, annotations, analyses, layouts with shared bytes |
| `hook_detection_test.cc` | User overloads are recognised, also if they return exactly what Cista's function for the same type returns. Functions of a base class are not skipped |
| `container_model_test.cc` | Every container alias has a model and both type hashes; a new one fails until it is described |
| `crafted_buffer_test.cc` | Buffers with overlapping objects are rejected, and corrupted ones never cause an access outside the buffer |
| `loadable_types_test.cc` | One function for a type is enough to load it, also a `serialize` for one target or mode only. The value of a `strong` is converted, checked and freed, unless you have a function for the `strong` type. What to do for a target that Cista does not know |
| `rtree_test.cc` | Every tree that `insert` and `delete` leave behind can be loaded, and nothing of a deleted entry reaches a buffer. A node is saved with few writes, and holds the entries in use and zeros. Searching, inserting and the resulting trees are exactly as if the rectangles were compared number by number |
| `save_target_test.cc` | The bytes are the same for new and used buffers, for a file, and for a target that Cista does not know. They do not depend on where the blocks are in memory |
| `file_test.cc`, `buffer_test.cc` | Objects larger than the cache of a file, or than one part of a copy, are saved correctly, also behind existing content. Random writes to the cache give the same bytes as in memory. Errors of a full disk are reported, wherever they happen. After an exception, a file does not use the object any more |
| `mmap_test.cc` | The file has its final size and content when the mapping is destroyed; saving behind other content, with and without unused space; a full disk leaves the file as it was |
| `deep_check_test.cc` | `DEEP_CHECK` checks targets that are next to each other, in the last byte, or at the same address with several types, also if there are many. With `UNCHECKED`, a target can be outside of the buffer |
| `visited_objects_test.cc` | The set and the bits of `DEEP_CHECK` together remember the same objects as a plain `std::set`, also for addresses outside of the buffer and without alignment |
| `indexed_pointer_test.cc` | Pointers into many indexed vectors are found, whatever the order of their memory, and also if the element is saved a second time later |
| `equality_test.cc` | `equal_to` and the operators of strings compare values, not memory: padding, NaN, -0.0, offset pointers, bytes behind the end of a string |
| `hash_table_copy_test.cc` | A copied hash table is independent, has the same entries and the capacity of a new table with these entries, also if the table has been loaded or has pointers as keys. An exception while copying loses no memory. `reserve()` gives the capacity of a table that has grown, and no entry moves afterwards. After random changes, no entry is lost when deleted slots are made free, and a large table does not grow because of them |
| `zero_padding_test.cc` | `ZERO_PADDING` clears every byte of padding and no other one |
| `range_table_test.cc` | The table of indexed vectors agrees with a `std::map`, for any order, overlap and equal addresses |
| `pointer_table_test.cc` | Pointers that are resolved at the end find the same objects as pointers that are resolved at once |
| `ctrl_bytes_test.cc` | Reading eight control bytes at a time gives the same result as reading one, for every value at every position |
| `prediction_test.cc` | Whatever is loaded with the prediction passes the usual checks, too: with every byte of several buffers changed. Valid buffers in another order are still loaded |
| `block_order_test.cc` | `serialize()` and `deserialize()` have the same order. Buffers in another order get the second pass, and can still be loaded |
| `byte_order_test.cc` | Converting 32 bytes at a time gives the same bytes as converting every number and clearing every gap |
| `large_array_test.cc` | Large arrays do not exceed compiler limits |
| `cista-compile-fail-test` | 55 files that must fail with their expected message, among them every way to read a bit-field without reflection, and loading types that Cista cannot read |
| `cista-test-mixed-backends` | Two backends linked into one program |
| `cista-fuzz-replay` | All 8 fuzz targets with the engine, 5,000 mutations each, with address and undefined-behaviour sanitizers |
| `cista-test-ubsan` | Compile-time hashes still build with `-fsanitize=undefined` |

`cista-test` and `cista-test-single-header` run the test files in C++17, the same names
with `-26` run them in C++26. `.github/workflows/cpp26.yml` runs all of this with GCC 16.
Its benchmark job, built at `-O3`, fails if a workload executes over 5% more instructions
than Cista++ `master` (or more than its limit in `tools/bench/exceptions.txt`), or if the
engine misses the targets in `tools/bench/targets-engine.txt`.

To run the engine tests locally:

```sh
cmake -G Ninja -S . -B build -DCISTA_FMT=OFF -DCMAKE_CXX_COMPILER=g++-16 \
  -DCMAKE_BUILD_TYPE=Release -DCISTA_REFLECTION=ON
cmake --build build --target cista-test-26 cista-compile-fail-test
(cd build && ./cista-test-26)
```

The workflow file has the options of the other configurations.

Results of a local run on 2026-12-31, on Linux with GCC 16.2 unless noted, with
upstream's `b42da7b` merged:

| Configuration | Program | Passed |
|---|---|---|
| Engine | `cista-test-26` | 600 of 600 |
| | `cista-test-single-header-26` | 598 of 598 |
| | `cista-test-mixed-backends` | yes |
| | `cista-compile-fail-test` | 55 of 55 |
| | `cista-fuzz-replay` | yes |
| Engine, address and undefined behaviour sanitizers | `cista-test-26` | 600 of 600, no reports |
| Engine, under valgrind | `cista-test-26` | 600 of 600, no errors or leaks |
| Engine, `CISTA_ENGINE_CONSERVATIVE` | `cista-test-26` | 589 of 589 |
| Engine, run-time type hashes | `cista-test-26` | 599 of 599 |
| Engine, FNV1A | `cista-test-26` | 590 of 600 ¹ |
| Binding packs | `cista-test-26` | 539 of 539 |
| Legacy, C++26 | `cista-test-26` | 525 of 525 |
| Legacy, C++17 | `cista-test` | 523 of 523 |
| | `cista-test-single-header` | 521 of 521 |
| | `cista-test-ubsan` | 10 of 10 |
| Legacy, C++17, under valgrind | `cista-test` | 523 of 523, no errors or leaks |
| Legacy, C++23 | `cista-test-23` | 525 of 525 |
| Legacy, C++17, GCC 13 | `cista-test` | 523 of 523 |
| Legacy, C++17, Clang 23 | `cista-test` | 523 of 523 |
| Legacy, C++17, GCC 13, 32 bits ² | `cista-test` | 523 of 523 |
| | `cista-test`, `CISTA_64BIT_OFFSET` | 475 of 475 |
| Legacy, C++17, MSVC 19.52, 64 and 32 bits ³ | `cista-test` | 518 of 518 |
| | `cista-test-single-header` | 516 of 516 |
| Legacy, C++17, MSVC 19.52, 32 bits, `CISTA_64BIT_OFFSET` ³ | `cista-test` | 470 of 470 |
| | `cista-test-single-header` | 468 of 468 |

¹ The other 10, the `graph` tests, compare with checksums of WYHASH. They fail in the
same way on Cista++ `master` with this setting. CI leaves them out of its run with
FNV1A. The tests do not compile with XXH3 there, nor here.

² Built with `-m32 -malign-double`, and run with QEMU. MSVC, which CI uses for 32 bits, aligns
64-bit numbers like this.

³ Run by CI on Windows, in Debug and Release.

The totals differ because some tests exist only for certain backends.

The tests write files with fixed names to the current directory. If several test
programs run at once, give each its own directory; otherwise the file tests can fail.

## 13. Known limits

- **Compilers.** The C++26 backends support GCC only. Clang and MSVC are tested with the
  C++17 backend.
- **Specializations of Cista's functions.** The engine does not see them. One that
  returns `generic_tag<T>` compiles and is left out without a diagnostic (section 8.2).
- **Late `type_hash` overloads.** With GCC 12 or newer, an overload that is declared after
  the first use of `type_hash_v` for the type is ignored without a diagnostic
  (section 8.1).
- **Types with only a `serialize` of their own.** Loading checks nothing inside of them
  (section 3).
- **A `serialize` that loading does not find.** Loading does not find a `serialize` that
  exists only for a target of your own, or only for a mode that has nothing to do with
  the one for loading (section 10.1). If Cista cannot read the type, loading does not
  compile. For a `strong` type there is no diagnostic: its value is loaded like any
  other. If the function saves something else, the load can throw, and with `UNCHECKED`
  it can access memory outside the buffer. If the function returns `auto` and its body
  does not compile for the targets of Cista, loading does not compile, either. In all
  three cases, an empty `check_state` for the type is enough.
- **Big endian.** `SERIALIZE_BIG_ENDIAN` does not convert floating-point numbers of more
  than 8 bytes (`long double`), or the number of bits in a class derived from `bitvec`.
  They keep the byte order of the machine that wrote the buffer. Buffers with such
  values are not portable between machines with different byte orders, and loading
  notices at most a number of bits that does not fit.
- **Buffers in another order.** The prediction of section 10.4 assumes the order of
  `serialize()`. A valid buffer that something else has written, or whose blocks have been
  moved, is loaded correctly, but takes up to 1.7 times as long as without the
  prediction.
- **Techniques for one platform.** The prediction needs 64-bit addresses, converting whole
  structs an x86-64 processor with AVX2, the cache for files a POSIX system, and pages of
  2 MB Linux.
- **Alignment above 16.** Memory blocks with such an alignment lose it if the buffer moves
  while it grows. Then loading fails with "ptr alignment". The engine avoids this when it
  saves directly to a new buffer, which gets its final size at once (section 10.4). An
  object that has such an alignment itself starts where the buffer starts, so it needs a
  buffer with this alignment, which the one that `serialize()` returns only has by chance.
- **Deleted entries of an `mm_rtree`** stay in its file until their place is used again
  or their whole node is freed, because its nodes are used directly in the file and are
  never saved. The baseline does not clear freed nodes, either.
- **Base classes with functions of their own, in C++26 without reflection.** A struct
  that inherits all its members from such a class of yours is read member by member,
  and the functions are not called (section 3). C++17 and the engine reject the
  struct.
- **Strict enums in unions** are not checked (section 4).
- **Fuzzing.** The engine cannot use libFuzzer, which needs Clang. The replay driver
  mutates a seed but does not search for new coverage.
- **Hashes across compilers.** The type hashes of enums, floats, `chrono` types and
  `strong` tags contain names spelled by the compiler. GCC 16 and Clang 23 spell most
  of them alike, and those hashes are equal. They differ for `long` as a template
  argument (`long int` with GCC) and for names in inline namespaces, such as the
  clocks of libstdc++. A `time_point`, or an enum nested in `holder<long>`, therefore
  has another hash, and its buffers are not portable between the two compilers with
  `WITH_VERSION`. The baseline has the same limit. The schema hash contains such
  names, too.

## 14. Source map

Paths are relative to `include/cista/`.

| File | Content |
|---|---|
| `reflection/backend.h` | Backend selection |
| `reflection/type_model.h` | Members, layout, names, annotations |
| `reflection/schema.h` | Schema hash, schema evolution, enum checks |
| `reflection/to_tuple.h` | Member access (generated by `tools/to_tuple_generator`) |
| `reflection/for_each_field.h` | Iteration without tuples |
| `reflection/printable.h`, `reflection/member_index.h` | Printing and the index of a member (section 5) |
| `engine/overload_tags.h` | Return types of Cista's own functions |
| `engine/overload_query.h` | Which function a call picks, and whether there is any for a type |
| `engine/container_model.h` | One description per container |
| `engine/save_analysis.h` | What saving may skip, the walk through the type graph, error messages |
| `engine/load_analysis.h` | What loading may skip |
| `engine/memory_target.h` | Saving directly to memory |
| `engine/prefetch.h` | Loading scattered blocks ahead |
| `engine/predict.h` | Predicting where the blocks are |
| `engine/byte_order.h` | Converting whole structs to another byte order, and clearing their padding |
| `engine/pointer_table.h` | Resolving non-owning pointers at the end |
| `engine/range_table.h` | Finding the indexed vector that a pointer points into |
| `engine/visited_objects.h` | Which objects `DEEP_CHECK` has already visited |
| `engine/ctrl_bytes.h` | The control bytes of hash tables, eight at a time |
| `engine/padding.h` | Padding of `cista_members()` types |
| `engine/byte_range.h` | A range of bytes in an object |
| `type_hash/type_hash.h` | Hash rules, evaluation at compile time and run time |
| `type_hash/hashed_members.h` | The member list shared by both type hashes |
| `type_hash/static_type_hash.h` | The static type hash |
| `equal_to.h`, `hashing.h` | Comparing and hashing values, bitwise equality |
| `mode.h` | The modes, `WITH_SCHEMA_HASH` and `ZERO_PADDING` included |
| `targets/buf.h` | Writing to a buffer |
| `targets/file.h` | Writing to a file, and its cache |
| `huge_pages.h` | Asking Linux for pages of 2 MB |
| `serialization.h` | Public functions, contexts, and the code that runs |
| `attributes.h` | `CISTA_COLD`, `CISTA_NEVER_INLINE`, `CISTA_INDETERMINATE` |

Outside of it: `tools/to_tuple_generator` generates `to_tuple.h`, `tools/bench` has the
benchmarks, and `tools/fuzz/replay_main.cc` is the replay driver of the fuzz targets.

## 15. Background

Why the implementation looks the way it does. You do not need this section to use Cista.

### 15.1 Parts of C++26 in use

| Paper | Content | Used for |
|---|---|---|
| [P2996](https://wg21.link/P2996) | Reflection: `^^`, `[: :]`, `<meta>` | the type model |
| [P1306](https://wg21.link/P1306) | Expansion statements: `template for` | loops over members |
| [P3394](https://wg21.link/P3394) | Annotations: `[[=value]]` | section 4 |
| [P3293](https://wg21.link/P3293) | Splicing a base class | base classes of `reflect` types |
| [P3491](https://wg21.link/P3491) | `define_static_string` | names and messages |
| [P2741](https://wg21.link/P2741) | Computed `static_assert` messages | errors with a member path |
| [P1061](https://wg21.link/P1061) | Structured bindings that introduce a pack | the binding-pack backend |
| [P2795](https://wg21.link/P2795) | `[[indeterminate]]` | large local variables: C++26 fills them with a fixed value first otherwise |

C++26 cannot generate functions. `define_aggregate` generates types only, and schema
evolution uses it for old layouts.

### 15.2 Why not simply list the members

Replacing the C++17 ladder by a loop over `nonstatic_data_members_of` looks sufficient, but
changes what existing types mean:

- Members of base classes are lost without an error, both next to members of the derived
  class and in `struct d : b {}`.
- `std::array` becomes a struct with one member, and a C array is no class at all.
- Structs with anonymous members are accepted, although no other build can read them.

Hence the classification of section 9.2. Listing members also makes nothing faster at
run time: the optimizer already turned the run-time member offsets of C++17 into
constants. It helps the compiler only, because the tuples of the C++17 implementation
were what made wide structs expensive to compile. The speed at run time comes from the
analyses.

### 15.3 What needs reflection

| Technique | Needs reflection |
|---|---|
| Direct loops over members, verbatim analysis | not in principle: a pack has the member types, but no private members and no bases with data |
| Pointer elision | in practice: it searches a type graph that can have cycles, which is hard to write with templates |
| Padding and bitwise equality at compile time | yes: the offsets of members are not constants otherwise |
| Saving directly to memory, loading ahead, prediction, one pass instead of two | in practice: they rely on the analyses, and must know that no function of yours takes part |
| Converting whole structs | yes: the offsets of members are not constants otherwise |
| Names, annotations, private members, bases with data | yes |
| Type hash as a constant | no: it needs GCC 12 or newer, in any language mode (section 9.4) |
| Detection of `type_hash` overloads and of types that nothing can load | no: every build has it |

The analyses exist with reflection only, because a GCC that has binding packs has
reflection, too.

### 15.4 Decisions

| Decision | Reason |
|---|---|
| Keep the binding packs | GCC's reflection is new. If it fails, `CISTA_NO_REFLECTION` still compiles wide structs quickly |
| Keep the C++17 ladder at 128 members | A higher limit makes a larger header for everyone; C++26 builds have no limit |
| Accept more than 128 members, empty bases and C arrays without annotation | Their meaning is obvious and no member is left out. `CISTA_PORTABLE` rejects them |
| Require `reflect` for bases with data, private members and bit-fields | There is a real choice, or a risk of losing data |
| No macro that hides annotations from other compilers | Two builds would read the same type differently. For the same reason, `cista::attr` exists in reflection builds only: GCC in C++17 mode ignores unknown annotations with a warning |
| `ZERO_PADDING` is a mode, not the default | It takes an extra pass over the elements of a container |
| The schema hash is separate from the type hash and covers names | Existing buffers stay valid. A rename is noticed on purpose |
| `CISTA_PRINTABLE` prints no names | Its output must not depend on the build |
| `buf::write(pos, value)` still checks bounds | Leaving the check out would change the interface that user-written targets implement |
| `cista_member_offset` still uses `offsetof` | It also names nested members (`h_.ptr_`), which a reflection cannot. Constant offsets from reflection are not faster |
| Set the private end pointer of `std::vector` | There is no other way to write to its memory without setting it to 0 first, which takes as long as the copy. `serialize()` returns a `std::vector`, so another type would break existing code |
| The prediction runs the checks of the containers | A list of expected addresses would be a second description of each container. Only `vector`, `string` and `unique_ptr` have their own short conditions |
| The cache for files has 4 MB, not the whole file | Saving to a file must not need as much memory as saving to a buffer |
| No threads | Copying is limited by the memory, not by the processor |

### 15.5 Risks

- **One compiler.** Only GCC runs the engine, so a bug in GCC cannot be cross-checked with
  a second one. The golden files, written by a C++17 build, would show wrong output.
  `CISTA_NO_REFLECTION` is the way out.
- **A wrong analysis** would skip necessary work. Three things guard against it: unknown
  types are never skipped, `CISTA_ENGINE_CONSERVATIVE` must give the same bytes, and a
  container without a model fails a test.
- **New wire format.** The hashes of the types that only C++26 builds accept cannot
  change any more once a release has written them. Tests pin them.
- **Mixed builds** rely on both versions of a function writing the same bytes
  (section 8.3).
