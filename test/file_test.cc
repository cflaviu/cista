#include <cstdio>
#include <cstring>
#include <fstream>
#include <iostream>
#include <random>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "doctest.h"

#ifdef SINGLE_HEADER
#include "cista.h"
#else
#include "cista/containers/string.h"
#include "cista/containers/unique_ptr.h"
#include "cista/containers/vector.h"
#include "cista/reflection/for_each_field.h"
#include "cista/serialization.h"
#include "cista/targets/file.h"
#endif

using namespace cista;

TEST_CASE("file") {
  struct test {
    int a_ = 1;
    int b_ = 2;
    int c_ = 3;
  } t;

  struct test1 {
    uint64_t number_ = 77;
  } t1;

  auto start = cista::offset_t{};
  {
    file f{"test.bin", "w+"};
    start = f.write(&t, sizeof(t), std::alignment_of_v<test>);
    for_each_field(t, [start, i = 11, &t, &f](auto&& m) mutable {
      f.write(
          static_cast<size_t>(start + static_cast<offset_t>(
                                          reinterpret_cast<std::intptr_t>(&m) -
                                          reinterpret_cast<std::intptr_t>(&t))),
          i++);
    });

    start = f.write(&t1, sizeof(t1), std::alignment_of_v<test1>);
  }

  int i;
  std::ifstream f{"test.bin", std::ios_base::binary};
  for (int j = 0; j < 3; ++j) {
    f.read(reinterpret_cast<char*>(&i), sizeof(i));
    CHECK(i == 11 + j);
  }

  uint64_t number;
  f.seekg(start);
  f.read(reinterpret_cast<char*>(&number), sizeof(number));
  CHECK(number == 77);
}

// 800 kB of integers. While saving to a file, the check sum is computed in
// blocks of 512 kB that are read from the file. While loading, it is computed
// from memory. Both have to give the same result, whatever hash is used:
// otherwise, loading fails with "invalid checksum".
TEST_CASE("check sum of a file with more than one block") {
  constexpr auto const FILENAME = "large_checksum.bin";
  constexpr auto const MODE = mode::WITH_STATIC_VERSION | mode::WITH_INTEGRITY;

  auto v = offset::vector<std::uint64_t>{};
  for (auto i = 0U; i != 100000U; ++i) {
    v.push_back(i);
  }

  {
    auto f = file{FILENAME, "w+"};
    serialize<MODE>(f, v);
  }

  auto b = file{FILENAME, "r"}.content();
  CHECK(*deserialize<offset::vector<std::uint64_t>, MODE>(b) == v);

  // One changed bit in the last block is noticed.
  b.data()[b.size() - 1U] ^= 1U;
  CHECK_THROWS(deserialize<offset::vector<std::uint64_t>, MODE>(b));
}

// Reading starts at the beginning of the file every time, also after writing
// and after computing a checksum (which reads the file to the end).
TEST_CASE("file content can be read several times") {
  constexpr auto const FILENAME = "file_content.bin";
  auto const str = [](cista::buffer const& b) {
    return std::string{reinterpret_cast<char const*>(b.data()), b.size()};
  };

  {
    auto f = file{FILENAME, "w+"};
    f.write("hello", 5U, 1U);
    CHECK(str(f.content()) == "hello");
    f.write(" world", 6U, 1U);
    CHECK(str(f.content()) == "hello world");
  }

  {
    auto f = file{FILENAME, "r"};
    CHECK(str(f.content()) == "hello world");
    CHECK(str(f.content()) == "hello world");
    f.checksum();
    CHECK(str(f.content()) == "hello world");
  }

  CHECK(std::remove(FILENAME) == 0);
}

// The assignment closes the old file: its (buffered) content is written and it
// can be removed (Windows: only if it is not open anymore).
TEST_CASE("file move assignment closes the old file") {
  constexpr auto const A = "file_move_assign_a.bin";
  constexpr auto const B = "file_move_assign_b.bin";

  {
    auto f = file{A, "w+"};
    f.write("hello", 5U, 1U);
    f = file{B, "w+"};
    CHECK(file{A, "r"}.size() == 5U);
    CHECK(std::remove(A) == 0);

    // Moving a file to itself keeps it open.
    auto& same = f;
    f = std::move(same);
    f.write("abc", 3U, 1U);
  }

  CHECK(file{B, "r"}.size() == 3U);
  CHECK(std::remove(B) == 0);
}

// Every write to /dev/full fails like on a full disk. The few bytes of this
// value are only collected in memory first (by the C library). So the error
// occurs when they are written to the file at the end.
#ifdef __linux__
TEST_CASE("file save to a full disk") {
  struct test {
    int a_ = 1;
    int b_ = 2;
  } t;

  auto f = file{"/dev/full", "w+"};
  CHECK_THROWS(cista::serialize(f, t));
}
#endif

// While saving, a file keeps only the blocks in memory that were used last (64
// blocks of 64 kB). So the tests below use larger objects, with offsets that
// are set when their block is not in memory anymore.
namespace {

struct level {
  offset::vector<std::uint32_t> numbers_;
  offset::unique_ptr<level> next_;
  offset::vector<offset::string> names_;
};

// The numbers and the next level are written before the names. So every level
// is in another block, and the offset of its names is set when all levels
// behind it have been written.
offset::unique_ptr<level> make_levels(std::size_t const n) {
  auto first = offset::unique_ptr<level>{};
  for (auto i = std::size_t{0U}; i != n; ++i) {
    auto l = offset::make_unique<level>();
    l->numbers_.resize(20000U, static_cast<std::uint32_t>(i));
    for (auto j = std::size_t{0U}; j != (i == n / 2U ? 10000U : 50U); ++j) {
      l->names_.emplace_back("too long to be stored in the string itself: " +
                             std::to_string(i * j));
    }
    l->next_ = std::move(first);
    first = std::move(l);
  }
  return first;
}

template <typename A, typename B>
bool is_equal(A const& a, B const& b) {
  return a.size() == b.size() && std::memcmp(a.data(), b.data(), a.size()) == 0;
}

}  // namespace

TEST_CASE("a large object has the same bytes in a file and in memory") {
  constexpr auto const FILENAME = "file_large_object.bin";
  constexpr auto const MODE = mode::WITH_INTEGRITY;

  auto const levels = make_levels(100U);
  auto const expected = serialize<MODE>(levels);
  REQUIRE(expected.size() > 2U * 64U * 65536U);

  {
    // The checksum is written after the file has been read to compute it.
    auto f = file{FILENAME, "w+"};
    serialize<MODE>(f, levels);
    CHECK(f.size() == expected.size());
    CHECK(is_equal(f.content(), expected));
  }

  auto b = file{FILENAME, "r"}.content();
  CHECK(is_equal(b, expected));
  auto const& loaded = *deserialize<offset::unique_ptr<level>, MODE>(b);
  CHECK(loaded->names_ == levels->names_);
  CHECK(loaded->next_->numbers_ == levels->next_->numbers_);

  CHECK(std::remove(FILENAME) == 0);
}

TEST_CASE("a large object is written behind the content of a file") {
  constexpr auto const FILENAME = "file_append_object.bin";

  auto const levels = make_levels(70U);
  for (auto const size : {13U, 200001U}) {
    auto const before = std::vector<std::uint8_t>(size, 0xAAU);
    auto expected = buf<byte_buf>{};
    expected.write(before.data(), before.size());
    serialize(expected, levels);

    {
      auto f = file{FILENAME, "w+"};
      f.write(before.data(), before.size(), 1U);
    }
    {
      auto f = file{FILENAME, "r+"};
      serialize(f, levels);
    }
    CHECK(is_equal(file{FILENAME, "r"}.content(), expected.buf_));
  }

  CHECK(std::remove(FILENAME) == 0);
}

// Small values, one after the other and at every position that an alignment of
// 8 can meet.
TEST_CASE("small objects are written behind the content of a file") {
  constexpr auto const FILENAME = "file_append_small.bin";

  auto names = offset::vector<offset::string>{};
  names.emplace_back("short");
  names.emplace_back("a name that is not stored in the string itself");
  auto const number = std::uint64_t{42U};
  for (auto size = 0U; size != 18U; ++size) {
    CAPTURE(size);
    auto const before = std::vector<std::uint8_t>(size, 0xAAU);
    auto expected = buf<byte_buf>{};
    auto const save = [&](auto& target) {
      if (!before.empty()) {
        target.write(before.data(), before.size(), 1U);
      }
      serialize(target, names);
      serialize(target, number);
      serialize<mode::WITH_INTEGRITY>(target, names);
    };
    save(expected);
    {
      auto f = file{FILENAME, "w+"};
      save(f);
      CHECK(is_equal(f.content(), expected.buf_));
    }
    CHECK(is_equal(file{FILENAME, "r"}.content(), expected.buf_));
  }

  CHECK(std::remove(FILENAME) == 0);
}

// Random writes, compared with the same writes to memory: with and without an
// alignment, up to several blocks at once, with values that are in two blocks.
TEST_CASE("cached writes to a file") {
  constexpr auto const FILENAME = "file_cached_writes.bin";

  auto rnd = std::mt19937{42U};
  auto const below = [&](std::size_t const n) { return rnd() % n; };
  auto src = std::vector<std::uint8_t>(400000U);
  for (auto& byte : src) {
    byte = static_cast<std::uint8_t>(rnd());
  }

  auto f = file{FILENAME, "w+"};
  auto expected = std::vector<std::uint8_t>{};
  auto const append = [&](std::size_t const max_size) {
    auto const size = std::size_t{1U + below(max_size)};
    auto const from = static_cast<std::ptrdiff_t>(below(src.size() - size));
    auto const alignment = std::size_t{1U} << below(5U);
    auto const pos = (expected.size() + alignment - 1U) / alignment * alignment;
    CHECK(f.write(&src[static_cast<std::size_t>(from)], size, alignment) ==
          static_cast<offset_t>(pos));
    expected.resize(pos);
    expected.insert(end(expected), begin(src) + from,
                    begin(src) + from + static_cast<std::ptrdiff_t>(size));
  };
  auto const change = [&](auto const value) {
    auto const pos = std::size_t{below(expected.size() - sizeof(value))};
    f.write(pos, value);
    std::memcpy(&expected[pos], &value, sizeof(value));
  };

  for (auto i = 0U; i != 7U; ++i) {
    append(100U);
    f.start_caching();
    for (auto j = 0U; j != 30U; ++j) {
      append(j % 15U == 0U ? 300000U : 50000U);
      for (auto k = 0U; k != 8U; ++k) {
        append(100U);
        change(static_cast<std::uint8_t>(rnd()));
        change(static_cast<std::uint32_t>(rnd()));
        change(std::uint64_t{rnd()} * rnd());
      }
    }
    if (i % 3U == 0U) {
      auto const start = std::size_t{below(expected.size())};
      CHECK(f.checksum(static_cast<offset_t>(start)) ==
            checksum(std::string_view{
                reinterpret_cast<char const*>(&expected[start]),
                expected.size() - start}));
      change(std::uint64_t{rnd()});
    }
    if (i % 4U == 0U) {
      f = file{};
      f = file{FILENAME, "r+"};
    } else if (i % 4U == 1U) {
      f.flush();
      change(static_cast<std::uint32_t>(rnd()));
    }
    CHECK(is_equal(f.content(), expected));
  }

  f = file{};
  CHECK(std::remove(FILENAME) == 0);
}

// Every write to a file that is only open for reading fails. The error occurs
// while writing a large object, and at the end of writing a small one.
TEST_CASE("errors while saving to a file") {
  constexpr auto const FILENAME = "file_read_only.bin";
  {
    file{FILENAME, "w+"}.write("hello", 5U, 1U);
  }

  auto numbers = offset::vector<std::uint64_t>{};
  numbers.resize(100000U);
  auto names = offset::vector<offset::string>{};
  names.resize(1000U, "one of a few names that fit into one block");

  {
    auto f = file{FILENAME, "r"};
    CHECK_THROWS(serialize(f, *make_levels(70U)));
    CHECK_THROWS(serialize(f, numbers));
    CHECK_THROWS(serialize(f, names));
  }
  CHECK(file{FILENAME, "r"}.size() == 5U);

  CHECK(std::remove(FILENAME) == 0);
}

#ifndef _WIN32
// Blocks that are not in memory anymore cannot be read. They are changed in the
// file.
TEST_CASE("a large object is saved to a file that is only open for writing") {
  constexpr auto const FILENAME = "file_write_only.bin";

  auto const levels = make_levels(100U);
  {
    auto f = file{FILENAME, "w"};
    serialize(f, levels);
  }
  CHECK(is_equal(file{FILENAME, "r"}.content(), serialize(levels)));

  CHECK(std::remove(FILENAME) == 0);
}
#endif
