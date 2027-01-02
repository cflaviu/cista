<p align="center">
    <a href="https://isocpp.org/">
        <img src="https://img.shields.io/badge/language-C%2B%2B17%20%7C%20C%2B%2B26-blue.svg">
    </a>
    <a href="https://github.com/cflaviu/wirebuf/actions/workflows/linux.yml">
        <img src="https://github.com/cflaviu/wirebuf/actions/workflows/linux.yml/badge.svg?branch=main">
    </a>
    <a href="https://github.com/cflaviu/wirebuf/actions/workflows/windows.yml">
        <img src="https://github.com/cflaviu/wirebuf/actions/workflows/windows.yml/badge.svg?branch=main">
    </a>
    <a href="https://github.com/cflaviu/wirebuf/actions/workflows/cpp26.yml">
        <img src="https://github.com/cflaviu/wirebuf/actions/workflows/cpp26.yml/badge.svg?branch=main">
    </a>
    <a href="https://opensource.org/licenses/MIT" >
        <img src="https://img.shields.io/github/license/cflaviu/wirebuf">
    </a>
</p>

# Wirebuf: Zero-Copy C++ Serialization & Reflection

**Wirebuf is a fork of [Cista++](https://github.com/felixguendling/cista) by Felix Gündling, with C++26 reflection support and performance improvements.**

It is an open source (MIT license) library for high-performance serialization and deserialization of native C++ data structures, including containers, pointers and cyclic references. It works with C++17 and can use [static reflection](#c26-reflection) in C++26.

What Wirebuf adds to Cista++:

  - **C++26 reflection:** private members, base classes and bit-fields work with one annotation. Needs GCC 16 or newer.
  - **Performance:** saving and loading are faster than in Cista++, on average by these factors:

    | Build (GCC 16, `-O2`) | Save | Load |
    | :--- | ---: | ---: |
    | Original Cista++ `master` ([`4d94489`](https://github.com/felixguendling/cista/commit/4d944895df53532dda89415d2ffbf3880001dad9), 2026-12-23 19:54:29 UTC), C++17 | 1.0× | 1.0× |
    | Improved Cista++ `master` ([`b42da7b`](https://github.com/felixguendling/cista/commit/b42da7b39f1a1afdaf2beb584691ec2d4a45b951), 2026-12-30 20:52:22 UTC), C++17 | 2.1× | 7.8× |
    | Wirebuf `main`, C++17 | 4.1× | 12× |
    | Wirebuf `main`, C++26 reflection | **7.2×** | **20×** |

    The original Cista++ `master` is the last version before this work. The improved one has adopted several optimizations of this work. Compared with the improved one, saving is 3.4 times and loading 2.6 times as fast with C++26 reflection, and 2.0 and 1.6 times with C++17. Messages with a type hash gain the most. Without them, these averages are 2.7 and 2.0 times with reflection, and 1.5 and 1.2 times with C++17. Files are not included: saving 30,000 records with strings and vectors to one is more than 300 times as fast as with the improved Cista++ `master`. The averages do not include these gains over it in C++17 either: loading a graph with `DEEP_CHECK` is 13 times as fast, loading a vector of bools 48 times, copying a hash map 60 times, and searching an `rtree` 3.2 times. A few cases are slower. See the [measurements](docs/cpp26-implementation.md#11-performance) and the [performance report](docs/cpp26-performance-report.md).

What stays the same: the code still uses the names of Cista++, such as the namespace `cista`, the include path `cista/` and the `CISTA_` macros. The serialized format has not changed either.

# Features

*Single header - no dependencies. No macros. No source code generation.*

  - Zero-copy loading: deserialized data is used directly in the buffer, without copying it.
  - Raw performance - use your native structs. Supports modification/resizing of deserialized data!
  - Supports complex and cyclic data structures including cyclic references, recursive data structures, etc.
  - Save 50% memory: serialize directly to the filesystem if needed, no intermediate buffer required.
  - Fuzzing-checked though continuous fuzzing using LLVMs LibFuzzer.
  - Comes with a serializable high-performance hash map and hash set implementation based on [Google's Swiss Table](https://abseil.io/blog/20180927-swisstables).
  - Reduce boilerplate code: automatic derivation of hash and equality functions.
  - Built-in optional automatic data structure versioning through recursive type hashing.
  - Optional check sum to prevent deserialization of corrupt data.
  - Compatible with Clang, GCC, and MSVC

The underlying reflection mechanism can be used in [other ways](https://cista.rocks/#reflection), too!

**Examples:**

Clone this repository, add its `include` directory to your include path and try it out.

Simple example writing to a buffer:

```cpp
namespace data = cista::raw;
struct my_struct {  // Define your struct.
  int a_{0};
  struct inner {
      data::string b_;
  } j;
};

std::vector<unsigned char> buf;
{  // Serialize.
  my_struct obj{1, {data::string{"test"}}};
  buf = cista::serialize(obj);
}

// Deserialize.
auto deserialized = cista::deserialize<my_struct>(buf);
assert(deserialized->j.b_ == data::string{"test"});
```

Advanced example writing a hash map to a memory mapped file:

```cpp
namespace data = cista::offset;
constexpr auto const MODE =  // opt. versioning + check sum
    cista::mode::WITH_STATIC_VERSION | cista::mode::WITH_INTEGRITY;

struct pos { int x, y; };
using pos_map =  // Automatic deduction of hash & equality
    data::hash_map<data::vector<pos>,
                   data::hash_set<data::string>>;

{  // Serialize.
  auto positions =
      pos_map{{{{1, 2}, {3, 4}}, {"hello", "cista"}},
              {{{5, 6}, {7, 8}}, {"hello", "world"}}};
  cista::buf mmap{cista::mmap{"data"}};
  cista::serialize<MODE>(mmap, positions);
}

// Deserialize.
auto b = cista::mmap("data", cista::mmap::protection::READ);
auto positions = cista::deserialize<pos_map, MODE>(b);
```

Advanced example showing support for non-aggregate types like derived classes or classes with custom constructors:

```cpp
namespace data = cista::offset;
constexpr auto MODE = cista::mode::WITH_STATIC_VERSION;

struct parent {
  parent() = default;
  explicit parent(int a) : x_{a}, y_{a} {}
  auto cista_members() { return std::tie(x_, y_); }
  int x_, y_;
};
struct child : parent {
  child() = default;
  explicit child(int a) : parent{a}, z_{a} {}
  auto cista_members() {
    return std::tie(*static_cast<parent*>(this), z_);
  }
  int z_;
};

/*
 * Automatically defaulted for you:
 *   - de/serialization
 *   - hashing (use child in hash containers)
 *   - equality comparison
 *   - data structure version ("type hash")
 */
using t = data::hash_map<child, int>;

// ... usage, serialization as in the previous examples
```

High performance example for trusted data: reuses a reserved buffer and skips all checks when loading:

```cpp
namespace data = cista::offset;
constexpr auto const kMode = cista::mode::UNCHECKED;

struct entry {
  std::uint64_t id_;
  data::string name_;
};
using entries = data::vector<entry>;

auto buf = cista::buf<cista::buffer>{};  // Faster to reuse than std::vector.
buf.reserve(16 * 1024 * 1024);  // Expected size, still grows if needed.

for (auto const& batch : batches) {
  buf.reset();  // Keeps the memory for the next batch.
  cista::serialize<kMode>(buf, batch);
  send(buf.buf_);
}

// Deserialize.
auto e = cista::deserialize<entries, kMode>(buf.buf_);
```

# C++26 Reflection

Compiled as C++26 by GCC 16 or newer with `-freflection`, Wirebuf reads types with
static reflection. The serialized format stays the same.

  - Faster than the C++17 build without reflection: up to 4.4 times when saving and 5.8 times when loading (GCC 16, `-O2`). See the [measurements](docs/cpp26-implementation.md#11-performance).
  - Type hashes are constants: small messages with `WITH_VERSION` are saved and loaded more than 10 times as fast as in Cista++ (also in C++17, with GCC 12 or newer).
  - One annotation for private members, base classes and bit-fields, instead of `cista_members()`.
  - Annotations to skip members and to reject invalid enum values.
  - Member names for printing, and a schema hash that notices renamed members.

See [C++26 reflection engine](docs/cpp26-implementation.md) for how to use it and how it works.
Switching from Cista++? [Changes for existing code](docs/cpp26-implementation.md#8-changes-for-existing-code) also lists those that affect C++17 builds.

# Benchmarks

These are the published results of Cista++. They compare it with other libraries and were not measured with Wirebuf.
Have a look at the [benchmark repository](https://github.com/felixguendling/cpp-serialization-benchmark) for more details.
For Wirebuf compared with Cista++, see the [measurements](docs/cpp26-implementation.md#11-performance) and a more detailed [performance report](docs/cpp26-performance-report.md).

| Library                                               | Serialize      | Deserialize     | Fast Deserialize |   Traverse | Deserialize & Traverse |      Size  |
| :---                                                  |           ---: |            ---: |             ---: |       ---: |                   ---: |       ---: |
| [Cap’n Proto](https://capnproto.org/capnp-tool.html)  |       105 ms   |    **0.002 ms** |       **0.0 ms** |   356 ms   |               353 ms   |    50.5M   |
| [cereal](https://uscilab.github.io/cereal/index.html) |       239 ms   |    197.000 ms   |                - |   125 ms   |               322 ms   |    37.8M   |
| [Cista++](https://cista.rocks/) `offset`              |      **72 ms** |      0.053 ms   |       **0.0 ms** |   132 ms   |             **132 ms** |  **25.3M** |
| [Cista++](https://cista.rocks/) `raw`                 |      3555 ms   |     68.900 ms   |        21.5 ms   | **112 ms** |             **133 ms** |   176.4M   |
| [Flatbuffers](https://google.github.io/flatbuffers/)  |      2349 ms   |     15.400 ms   |       **0.0 ms** |   136 ms   |             **133 ms** |    63.0M   |


# Use Cases

Reader and writer should have the same pointer width. Loading data on systems with a different byte order (endianess) is supported.
Examples:

  - Asset loading for all kinds of applications (i.e. game assets, GIS data, large graphs, etc.)
  - Transferring data over network
  - shared memory applications

Currently, only C++17 software can read/write data.
But it should be possible to generate accessors
for other programming languages, too.

# Alternatives

If you need to be compatible with other programming languages
or require protocol evolution (downward compatibility)
you should look for another solution:

  - [Protocol Buffers](https://developers.google.com/protocol-buffers/)
  - [Cap’n Proto](https://capnproto.org/)
  - [Flatbuffers](https://google.github.io/flatbuffers/)
  - [cereal](https://uscilab.github.io/cereal/)
  - [Boost Serialization](https://www.boost.org/doc/libs/1_68_0/libs/serialization/doc/index.html)
  - [MessagePack](https://msgpack.org/)
  - [tser](https://github.com/KonanM/tser)
  - [... many more](https://en.wikipedia.org/wiki/Comparison_of_data_serialization_formats)

# Documentation

For what Wirebuf adds:

* [C++26 reflection engine](docs/cpp26-implementation.md)
* [Performance report](docs/cpp26-performance-report.md)

Everything else works as in Cista++, so its documentation applies:

* [Installation and Usage](https://github.com/felixguendling/cista/wiki/Installation-and-Usage)
* [Serialization Reference](https://github.com/felixguendling/cista/wiki/Serialization-Reference)
* [Custom (De-)Serialization Functions](https://github.com/felixguendling/cista/wiki/Custom-(De-)Serialization-Functions)
* [Data Structure Versioning](https://github.com/felixguendling/cista/wiki/Data-Structure-Versioning)
* [Hash Containers](https://github.com/felixguendling/cista/wiki/Hash-Containers)
  * [Hashing Framework](https://github.com/felixguendling/cista/wiki/Hashing-Framework)
  * [Equality Framework](https://github.com/felixguendling/cista/wiki/Equality-Framework)
  * [Benchmark](https://github.com/felixguendling/cista/wiki/Hash-Map-Benchmark)
* [Security](https://github.com/felixguendling/cista/wiki/Security)

# Contribute

Feel free to contribute (bug reports, pull requests, etc.)!
