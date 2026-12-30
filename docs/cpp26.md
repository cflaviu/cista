# Cista with C++26

Cista stays a C++17 library. When it is compiled as C++26 by GCC 16 or newer,
it reads types with static reflection (P2996) and uses what it learns about
them to generate faster code. Buffers and type hashes are the same in every
build.

The C++26 backends are supported on **GCC only** for now. Clang and MSVC keep
the C++17 implementation, unchanged.

## Backends

| Backend | Selected when | What it does |
|---|---|---|
| Reflection engine | `-std=c++26 -freflection` (GCC >= 16) | Reads members with `std::meta`, analyses each type and skips work the analyses rule out |
| Binding packs | C++26 without `-freflection` (or `CISTA_NO_REFLECTION`) | Reads members with `auto& [...p] = t;`: no tuples, no 128-member limit |
| Legacy | C++17, C++20, C++23 (or both `CISTA_NO_*` macros) | The C++17 code of earlier releases |

`cista::active_reflection_backend` and the macro `CISTA_BACKEND` tell which
one is active. Escape hatches: `CISTA_NO_REFLECTION`, `CISTA_NO_BINDING_PACKS`.

CMake: `CISTA_REFLECTION` and `CISTA_BINDING_PACKS` (`AUTO`, `ON`, `OFF`).
`OFF` defines the `CISTA_NO_*` macro for users of the `cista` target, `ON`
fails at configure time when the compiler cannot do it. `-freflection` is
never added to the `cista` target: add it to your own targets.

## What the reflection engine does

All of this is automatic. None of it changes a byte of the output.

- **Verbatim skipping.** A member whose serialized bytes are its memory bytes
  (integers without endian conversion, floats, enums, and structs, arrays,
  pairs, ... made of them) is not visited again after the block copy of its
  parent. A `vector` of such elements is saved with one copy and loaded with
  one bounds check.
- **Pointer elision.** If no raw pointer or `offset_ptr` can be reached from
  the root type, the serializer does not record where objects were written.
  `DEEP_CHECK` then also leaves out its second pass, unless loading converts
  values in place (raw pointers, `SERIALIZE_BIG_ENDIAN`): in a crafted buffer,
  that can change objects that have already been checked.
- **Check elision.** Members and elements lie inside an object that has just
  been checked, so they get no bounds and alignment check of their own.
  Pointers read from the buffer are always checked.
- **Compile-time type hash.** `mode::WITH_VERSION` writes a constant instead
  of computing the type hash with a `std::map` on every call.
  `cista::type_hash_v<T>` is that constant:

  ```cpp
  static_assert(cista::type_hash_v<my_root> == 0x226b2558b4431676ULL,
                "the wire format of my_root changed");
  ```

  It also works for types that are not default-constructible. It needs the
  default hash (FNV-1a) and GCC 12 or newer, in any language mode, and is
  turned off with `CISTA_NO_CT_TYPE_HASH`. If a type in the graph has its own
  `type_hash` overload, or if there are too many types for constant evaluation
  (more than 8,000, or nested more than 300 levels deep), the run-time value is
  used, computed once.
- **Bitwise equality.** `cista::equal_to` compares types without padding
  whose leaves are all integers or enums with one `memcmp`.
- **Direct member loops** with constant offsets, instead of callbacks and
  tuples.

Customisation points are respected: a type with its own `serialize`,
`deserialize`, `convert_endian_and_ptr`, `check_state`, `recurse` or
`type_hash` is handled exactly as before, and the engine assumes nothing about
it. This includes overloads for Cista's own templates, such as
`cista::array<my_type, 2>` or `cista::strong<int, my_tag>`, and overloads that
take a `serialization_context<Target, Mode>&`.

`CISTA_ENGINE_CONSERVATIVE` turns every analysis off (CI uses it to check that
the output does not change). `CISTA_NO_VERBATIM`, `CISTA_NO_PTR_ELISION` and
`CISTA_NO_CHECK_ELISION` turn off one each.

## Types the C++26 backends accept in addition

| Type | Legacy | Packs | Reflection |
|---|---|---|---|
| More than 128 members | no | yes | yes |
| Empty base class | no | yes | yes |
| All data in one base class (`struct D : B {}`) | no | yes | yes |
| C-array members (`int a[3]`) | no | yes | yes |
| Bases with data, private members, non-aggregates | `cista_members()` | `cista_members()` | `[[=cista::attr::reflect]]` |

The type hashes of these types are new wire format and are pinned by tests
(`test/cpp26_reflection_test.cc`). A type that uses them does not compile as
C++17. (Two kinds of C arrays do, and have the hash of the C++17 release in
every build: arrays with one element and arrays that `cista_members()` returns.)
Define `CISTA_PORTABLE` to make serializing such a type a compile
error in the C++26 builds too, for code that must also build as C++17.

## Reflection-only features

```cpp
#include "cista/serialization.h"

struct [[=cista::attr::reflect]] account : base {  // bases and private
  account() = default;                              // members are serialized
private:
  std::int64_t balance_;
  [[=cista::attr::skip]] std::int64_t cache_;  // written as 0
  [[=cista::attr::strict_enum]] state state_;   // checked on load
};

cista::field_names<point>();         // {"x", "y"}
cista::qualified_name<point>();      // "geo::point"
cista::for_each_field_named(p, [](std::string_view name, auto& value) {});
cista::member_index<&point::y>();    // 1, at compile time
cista::print(std::cout, p);          // {x=1, y=2}
```

- `CISTA_PRINTABLE_NAMED(cls)`: like `CISTA_PRINTABLE`, with member names.
  `CISTA_PRINTABLE(cls)` keeps printing values only, so that its output does
  not depend on the build.
- `[[=cista::attr::reflect]]`: an extension type. Direct bases are serialized
  as leading subobjects, in order, then the members, private ones included.
  This is what the documented `cista_members()` pattern
  (`std::tie(*static_cast<parent*>(this), z_)`) does, with the same type hash.
  Rejected with a message: polymorphic types, virtual bases, references,
  unions that hold pointers or containers. (Types with reference members can
  still be compared, hashed and visited; they cannot be serialized.)
- Bit-fields (extension types only): copied with the bytes of their object,
  compared (`equal_to` and `CISTA_COMPARABLE`) and hashed by value, and their
  widths are part of every type hash.
  They are not visited by `for_each_field` and `to_tuple` (a bit-field cannot
  be bound to a reference). `SERIALIZE_BIG_ENDIAN` is a compile error for such
  types, wherever they are nested: the bit order depends on the ABI.
- `[[=cista::attr::skip]]` (extension types only): the member is written as
  zero, and left out of `cista::hashing` and of equality. Its type must tolerate
  being all zero. Other members that share its bytes (neighbouring bit-fields,
  members in its tail padding) keep their values. Loading rejects a buffer in
  which the member is not zero (not with `UNCHECKED` or `CAST`), so reset it
  before you store a buffer that you have changed in place. The type hash and
  the schema hash cover the place that the member takes, but not its name or
  type: adding, moving, resizing or removing one changes them.
- `[[=cista::attr::strict_enum]]` / `[[=cista::attr::strict_flags]]`: loading
  rejects values that are not enumerators / bits outside the enumerators. On
  the enum type, the check applies wherever a value is stored: in members,
  bit-fields, arrays, containers, `optional`, `variant`, `strong`. On a
  member, it applies to an enum, a bit-field or an array of enums; on
  anything else it is a compile error. It also works in types with
  `cista_members()`, for listed members and for those that are left out.
- `mode::WITH_SCHEMA_HASH`: like `WITH_VERSION`, but the hash also covers
  member names, offsets, alignments and qualified type names: renaming or
  swapping members is noticed. It describes the members of every user type
  that can be reached: structs, class templates, unions, `cista_members()`
  types and classes with their own `serialize`. Exclusive with `WITH_VERSION`
  and `WITH_STATIC_VERSION`. Readers without reflection read such buffers with
  `mode::SKIP_VERSION`. `cista::schema_hash_v<T>` is the value.
- Schema evolution (prototype): `[[=cista::attr::since{N}]]` on a member,
  `cista::layout_at_version_t<T, N>` is the layout a version-N writer used,
  `cista::migrate<T>(old)` copies members by name. Flat structs only. The old
  layout keeps `skip`, bit-fields, `alignas` and `[[no_unique_address]]`; a
  layout that cannot be reproduced (packed types) is a compile error.

The annotation types exist only in reflection builds, so code that uses them
fails to compile elsewhere instead of being read differently.

## Error messages

A type that contains something without a serializer is reported with the path to
it:

```
cista: app::graph::edges[]::f (type app::foo) has no serializer; implement
cista_members() or serialize() for it, or mark it [[=cista::attr::reflect]]
```

`[]` is an element or the content of a container, `<1>` the second type of a
tuple or variant.

## All backends

- `mode::ZERO_PADDING`: padding, unused hash-map slots and unused `optional`
  and `variant` storage are written as zero, so equal values give equal
  buffers. Old readers read these buffers. Without reflection the padding of
  plain aggregates is found at run time. Members that a derived class keeps in
  the tail padding of its base are left alone. `cista_members()` types have
  rules of their own, see [below](#zero_padding-and-cista_members). The bytes of
  a union are copied as they are, because nobody knows which member is active:
  set all of them if the output has to be deterministic.
- `SERIALIZE_BIG_ENDIAN` converts vectors of integers and wide strings in
  blocks, and the header of a string or vector is written at once.
- C-array members are hashed by value (`cista::hashing`): `char` arrays up to
  the first zero, other arrays element by element.

### `ZERO_PADDING` and `cista_members()`

`cista_members()` may leave members out on purpose. They are copied with the
bytes of their object and keep their value, so Cista only zeroes a gap between
the listed members if it knows that the gap is padding:

| Type with `cista_members()` | Reflection | Packs, C++17 |
|---|---|---|
| Trivially copyable | zeroed | zeroed if the compiler has `__builtin_clear_padding` (GCC 11 or newer; Clang 23 has it, Clang 18 does not) or the type has the hook |
| Not trivially copyable (holds a string or a vector, for example) | zeroed | zeroed if the type has the hook, otherwise copied as it is |

The hook is a public member function that names the members left out:

```cpp
struct bits {
  auto cista_members() { return std::tie(blocks_); }
  auto cista_unlisted_members() { return std::tie(size_); }
  data::vector<std::uint64_t> blocks_;
  std::uint32_t size_{0};  // copied, but not part of the type hash
};
```

It has to name **every** member that `cista_members()` leaves out, those of base
classes included. Where Cista relies on the hook, a member that is in neither
list is taken for padding and written as 0. Reflection builds do not need the
hook and find the padding themselves, so a mistake in it only shows in the
other builds. A derived class does not inherit the hook, because it can have
members that the hook does not know: it needs one of its own.

`bitvec` has the hook: its padding is zeroed in every build. The hook changes
nothing in the other modes and is not part of the type hash.

## Migration notes

- In reflection builds, the generic `serialize`, `deserialize`,
  `convert_endian_and_ptr`, `check_state` and `recurse` return
  `cista::detail::generic_tag`. In all other builds this is `void`, as before.
  Code that only calls or overloads them is unaffected. Code that declares them
  itself has to use `cista::detail::generic_tag`, which works in every build
  (see `include/cista/containers/rtree.h`). Explicit specializations only
  compile without reflection: write an overload instead.
- The generic `type_hash` has other parameters in every build. Overloads of it
  keep working. A forward declaration in the old form does not link any more
  (include `cista/type_hash/type_hash.h` instead), and an explicit
  specialization does not compile: write an overload instead.
- In reflection builds, Cista's own overloads of these functions return
  `cista::detail::cista_overload`. Your overloads should keep returning `void`
  (or anything else): that is how the engine tells them from Cista's.
- `CISTA_PRINTABLE` and `cista::print` print C arrays as `[7, 8, 9]`, no longer
  as an address. `char` arrays are still printed as text, but never beyond their
  end.
- `serialization_context` has a third template parameter (`TrackPointers`,
  default `true`).
- Two translation units built with different backends can be linked: they
  write the same bytes (`test/mixed_backends`).
- `cista::type_hash_map_t` names the map that `type_hash` overloads take. It is
  an alias of `std::map<cista::hash_t, unsigned>`: existing overloads keep
  working.
- `serialization_context::compare` and `cista::remove_all` (for strings) were
  removed. Cista does not use them.
- `cstring` and `std::pair` can be used with `WITH_VERSION`.
- Wide-string characters (`u16string`, `u32string`) are now aligned in the
  buffer. Buffers in which they used to land on an odd offset change; those
  buffers failed the alignment check on load before. Nothing else changes.
- Fixed on the way: `cstring` is now checked on load (its heap pointer was
  never bounds-checked) and can be loaded from big-endian buffers; the
  `variant` overload of `convert_endian_and_ptr` could
  never be selected (it had a template parameter that could not be deduced);
  `test/nvec_test.cc` now checks `__cpp_lib_ranges_zip`.

Compared with earlier states of the reflection engine (never released):

- Types with `skip` members have other type hashes and another schema hash.
  Buffers of such types written with `WITH_VERSION`, `WITH_STATIC_VERSION` or
  `WITH_SCHEMA_HASH` are rejected: write them again, or read them once with
  `SKIP_VERSION`.
- Loading checks that `skip` members are zero.
- `strict_enum` and `strict_flags` are also checked in types with
  `cista_members()`, where they had no effect.
- A type with data members in more than one class of its hierarchy (in a base
  class and in the derived class, for example) is a compile error where it is
  compared, printed or visited, as in C++17: without `cista_members()` or
  `[[=cista::attr::reflect]]`, only some of its members were used.
- `[[=cista::attr::skip]]` on a member of a type with `cista_members()` is a
  compile error: it had no effect.
- A derived class does not inherit `cista_unlisted_members()`.
- `DEEP_CHECK` also runs its second pass if loading converts values in place
  and the type has containers. Big-endian loads of hash maps, and of vectors of
  structs that hold containers, take longer (86 % and 46 % more instructions
  when measured).

## Testing

- `test/golden`: type hashes and buffers written by the C++17 release; every
  backend must reproduce them byte for byte and load them with all checks on.
- `test/cpp26_reflection_test.cc`: superset types with pinned hashes, the
  reflection API, one test per customisation point, pointer reachability,
  skip, strict enums, schema hash, extension types, members that share bytes
  (tail padding, bit-fields, `[[no_unique_address]]`), old layouts.
- `test/crafted_buffer_test.cc`: buffers in which two objects use the same
  memory. `DEEP_CHECK` has to reject them in every build. A random test loads
  corrupted buffers and checks that nothing outside the buffer is used.
- `test/container_model_test.cc`: every container has a description for the
  engine and a type hash.
- `cista-compile-fail-test`: every file in `test/compile_fail` must fail with
  its expected message.
- `cista-test-mixed-backends`, `cista-fuzz-replay` (GCC replay of the fuzz
  targets), `tools/bench` (run time and compile time).
