#include <cstdio>
#include <cstring>
#include <algorithm>
#include <deque>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iostream>
#include <random>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "doctest.h"

#ifdef __linux__
#include <csignal>

#include <sys/resource.h>
#endif

#ifdef SINGLE_HEADER
#include "cista.h"
#else
#include "cista/containers/hash_map.h"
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

// The gap that an alignment needs can be larger than one block of zeros.
TEST_CASE("gaps in a file are filled with zeros") {
  constexpr auto const FILENAME = "file_gaps.bin";

  auto const number = std::uint64_t{0x0123456789ABCDEFU};
  for (auto alignment = std::size_t{1U}; alignment <= 4096U; alignment *= 2U) {
    CAPTURE(alignment);
    for (auto const size :
         {std::size_t{0U}, std::size_t{1U}, alignment / 2U, alignment - 1U,
          alignment, alignment + 1U, 2U * alignment + 17U}) {
      CAPTURE(size);
      auto expected = std::vector<std::uint8_t>(size, 0xAAU);
      auto f = file{FILENAME, "w+"};
      if (size != 0U) {
        f.write(expected.data(), size, 1U);
      }
      for (auto const caching : {false, true}) {
        CAPTURE(caching);
        if (caching) {
          f.start_caching();
        }
        for (auto i = 0U; i != 3U; ++i) {
          auto const start =
              (expected.size() + alignment - 1U) / alignment * alignment;
          expected.resize(start + sizeof(number));
          std::memcpy(&expected[start], &number, sizeof(number));
          CHECK(f.write(&number, sizeof(number), alignment) ==
                static_cast<offset_t>(start));
          CHECK(f.size_ == expected.size());
        }
      }
      f.flush();
      CHECK(is_equal(f.content(), expected));
    }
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
    auto const alignment = std::size_t{1U} << below(8U);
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

// The same with arrays that are only copied when they are changed. While the
// elements of one are visited, there are other writes, and arrays in the array.
namespace {

struct random_writer {
  explicit random_writer(file& f, unsigned const seed) : f_{f}, rnd_{seed} {}

  std::size_t below(std::size_t const n) { return rnd_() % n; }

  // Content that stays where it is, at any alignment of 8.
  std::uint8_t const* make_source(std::size_t const size) {
    auto& s = sources_.emplace_back(size + 4096U);
    for (auto i = std::size_t{0U}; i < s.size(); i += 1U + below(64U)) {
      s[i] = static_cast<std::uint8_t>(rnd_());
    }
    auto const start = reinterpret_cast<std::uintptr_t>(s.data());
    auto const page = (4096U - start % 4096U) % 4096U;
    return &s[below(3U) == 0U ? page - page % 8U : below(512U) * 8U];
  }

  void expect(offset_t const pos, std::uint8_t const* from,
              std::size_t const size, std::size_t const alignment) {
    auto const start =
        (expected_.size() + alignment - 1U) / alignment * alignment;
    REQUIRE(pos == static_cast<offset_t>(start));
    expected_.resize(start);
    expected_.insert(end(expected_), from, from + size);
  }

  void append(std::size_t const size) {
    auto const alignment = std::size_t{1U} << below(8U);
    auto const* const from = make_source(size);
    expect(f_.write(from, size, alignment), from, size, alignment);
  }

  void change(std::size_t const pos) {
    if (pos + 8U <= expected_.size()) {
      auto const value = std::uint64_t{rnd_()} * rnd_();
      f_.write(pos, value);
      std::memcpy(&expected_[pos], &value, sizeof(value));
    }
  }

  void append_array(unsigned const depth) {
    auto const size = (1U + below(depth == 0U ? 200000U : 50000U)) * 8U;
    auto const* const from = make_source(size);
    auto a = cista::detail::file_array{};
    auto const start =
        static_cast<std::size_t>(f_.write(from, size, std::size_t{8U}, a));
    expect(static_cast<offset_t>(start), from, size, 8U);

    // Some arrays are changed everywhere, some only here and there or never.
    auto const step = std::size_t{1U} << (3U + below(18U));
    for (auto i = below(2U * step); i < size; i += 1U + below(2U * step)) {
      change(start + i - i % 8U);
      switch (below(40U)) {
        case 0U: append(1U + below(300000U)); break;
        case 1U: change(below(expected_.size())); break;
        case 2U: change(start + below(size)); break;
        case 3U:
          if (depth != 3U) {
            append_array(depth + 1U);
          }
          break;
        case 4U:
          if (below(50U) == 0U) {
            check_checksum();
          }
          break;
        case 5U: change(start - std::min(start, 8U + below(1000U))); break;
        default: append(1U + below(60U));
      }
      if (expected_.size() > 20000000U) {
        break;
      }
    }
    f_.finish(a);
    change(start + below(size));
  }

  void check_checksum() {
    if (can_read_) {
      auto const start = below(expected_.size());
      CHECK(f_.checksum(static_cast<offset_t>(start)) ==
            checksum(std::string_view{
                reinterpret_cast<char const*>(&expected_[start]),
                expected_.size() - start}));
    }
  }

  file& f_;
  std::mt19937 rnd_;
  bool can_read_{true};
  std::vector<std::uint8_t> expected_;
  std::deque<std::vector<std::uint8_t>> sources_;
};

}  // namespace

TEST_CASE("cached writes to a file: arrays") {
  constexpr auto const FILENAME = "file_cached_arrays.bin";
  for (auto seed = 0U; seed != 12U; ++seed) {
    CAPTURE(seed);
#ifdef _WIN32
    auto const can_read = true;
#else
    auto const can_read = seed % 4U != 3U;
#endif
    auto expected = std::vector<std::uint8_t>{};
    {
      auto f = file{FILENAME, can_read ? "w+" : "w"};
      auto w = random_writer{f, seed};
      w.can_read_ = can_read;
      w.append(1U + w.below(100U));
      for (auto i = 0U; i != 3U; ++i) {
        f.start_caching();
        w.append_array(0U);
        f.flush();
        w.append(1U + w.below(1000U));
      }
      expected = std::move(w.expected_);
    }
    CHECK(is_equal(file{FILENAME, "r"}.content(), expected));
  }
  CHECK(std::remove(FILENAME) == 0);
}

// What is in front of an array and behind it is in the same blocks. If these
// have to be read from the file again, the array is not in it yet.
TEST_CASE("cached writes to a file: next to an array") {
  constexpr auto const FILENAME = "file_cached_next_to_array.bin";
  for (auto const size : {140000U, 400000U, 1000000U}) {
    for (auto const first_change : {0U, 139000U, 1000000U}) {
      for (auto const other : {100U, 5000000U}) {
        CAPTURE(size);
        CAPTURE(first_change);
        CAPTURE(other);
        auto expected = std::vector<std::uint8_t>{};
        {
          auto f = file{FILENAME, "w+"};
          auto w = random_writer{f, size};
          f.start_caching();
          w.append(1000U);
          auto const* const from = w.make_source(size);
          auto a = cista::detail::file_array{};
          auto const pos = f.write(from, size, std::size_t{8U}, a);
          w.expect(pos, from, size, 8U);
          auto const start = static_cast<std::size_t>(pos);
          auto const more = [&]() {
            // Less than what is written directly, and more than the cache has.
            for (auto n = 0U; n < other; n += 100000U) {
              w.append(std::min(other, 100000U));
            }
          };
          more();
          w.change(start - 8U);
          w.change(start + size);
          more();
          for (auto i = first_change; i < size; i += 50000U) {
            w.change(start + i);
            w.change(start - 16U);
            w.change(start + size + 8U);
          }
          f.finish(a);
          w.change(start + 8U);
          w.change(start + size - 8U);
          f.flush();
          expected = std::move(w.expected_);
        }
        CHECK(is_equal(file{FILENAME, "r"}.content(), expected));
      }
    }
  }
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

// Arrays of several MB whose elements have offsets. While these are set, parts
// of the array are in memory, parts are in the file, and some are in neither:
// they are only in the object that is being saved.
namespace large_arrays {

struct entry {
  std::uint64_t id_;
  offset::string text_;
};

struct group {
  offset::vector<entry> entries_;
  offset::vector<std::uint32_t> numbers_;
  offset::hash_map<offset::string, std::uint64_t> map_;
  offset::vector<offset::vector<offset::string>> nested_;
};

// An entry with an offset follows after "distance" others without one.
entry make_entry(std::size_t const i, std::size_t const distance) {
  auto e = entry{i, offset::string{"short"}};
  if (i % distance == 0U) {
    e.text_ =
        "a text that is not stored in the string itself: " + std::to_string(i);
  }
  return e;
}

// Every size is given in elements. An entry has 24 bytes.
group make_group(std::size_t const n_entries, std::size_t const distance,
                 std::size_t const n_numbers, std::size_t const n_map,
                 std::size_t const n_nested) {
  auto g = group{};
  for (auto i = std::size_t{0U}; i != n_entries; ++i) {
    g.entries_.emplace_back(make_entry(i, distance));
  }
  for (auto i = std::size_t{0U}; i != n_numbers; ++i) {
    g.numbers_.push_back(static_cast<std::uint32_t>(i * 7U));
  }
  for (auto i = std::size_t{0U}; i != n_map; ++i) {
    g.map_.emplace(
        offset::string{"the key with the number " + std::to_string(i)}, i);
  }
  for (auto i = std::size_t{0U}; i != n_nested; ++i) {
    auto& v = g.nested_.emplace_back();
    v.resize(static_cast<std::uint32_t>(i % 3U == 0U ? 9000U : i % 50U),
             offset::string{"a string in a vector in a vector"});
  }
  return g;
}

// The bytes in a file and in memory are the same, whatever is in the file
// before.
template <mode Mode, typename T>
void check(T const& value, std::initializer_list<std::size_t> const sizes,
           char const* const mode) {
  constexpr auto const FILENAME = "file_large_arrays.bin";
  for (auto const size : sizes) {
    CAPTURE(size);
    auto const before = std::vector<std::uint8_t>(size, 0xAAU);
    auto expected = buf<byte_buf>{};
    {
      auto f = file{FILENAME, mode};
      if (!before.empty()) {
        expected.write(before.data(), before.size(), 1U);
        f.write(before.data(), before.size(), 1U);
      }
      serialize<Mode>(expected, value);
      serialize<Mode>(f, value);
      CHECK(f.size() == expected.size());
    }
    CHECK(is_equal(file{FILENAME, "r"}.content(), expected.buf_));
  }
  CHECK(std::remove(FILENAME) == 0);
}

}  // namespace large_arrays

// From nearly every element to none: then whole parts of the array are never
// changed. 50,000 entries are 1.2 MB, 300,000 are 7.2 MB.
TEST_CASE("large arrays in a file: many and few offsets") {
  using namespace large_arrays;
  for (auto const distance : {1U, 3U, 1000U, 30000U, 1000000U}) {
    CAPTURE(distance);
    for (auto const n : {10000U, 50000U, 300000U}) {
      CAPTURE(n);
      auto const g = make_group(n, distance, 0U, 0U, 0U);
      check<mode::NONE>(g, {0U, 8U, 131072U}, "w+");
    }
  }
}

// The array starts everywhere near the limits of a block: 64 kB and 256 kB.
TEST_CASE("large arrays in a file: where they start and end") {
  using namespace large_arrays;
  auto const g = make_group(33000U, 5U, 10U, 0U, 0U);  // 3 * 256 kB + 5 kB
  for (auto const block : {65536U, 262144U}) {
    for (auto const i : {1U, 2U, 8U, 16U, 88U, 96U, 104U, 112U, 120U, 128U}) {
      check<mode::NONE>(g, {block - i, block + i, 2U * block - i}, "w+");
    }
  }
  for (auto n = 32760U; n < 32775U; ++n) {
    check<mode::NONE>(make_group(n, 7U, 1U, 0U, 0U), {0U, 7U}, "w+");
  }
}

TEST_CASE("large arrays in a file: one in another, and hash maps") {
  using namespace large_arrays;
  auto groups = offset::vector<group>{};
  groups.emplace_back(make_group(40000U, 2U, 90000U, 9000U, 10U));
  groups.emplace_back(make_group(100U, 2U, 500000U, 100U, 7U));
  groups.emplace_back(make_group(0U, 1U, 0U, 20000U, 0U));
  groups.emplace_back(make_group(90000U, 20000U, 3U, 0U, 1U));
  check<mode::NONE>(groups, {0U, 300000U}, "w+");
  check<mode::WITH_INTEGRITY>(groups, {0U, 70000U}, "w+");
  check<mode::SERIALIZE_BIG_ENDIAN>(groups, {0U}, "w+");
  check<mode::ZERO_PADDING | mode::WITH_STATIC_VERSION>(groups, {1U}, "w+");
#ifndef _WIN32
  check<mode::NONE>(groups, {0U, 300000U}, "w");
  check<mode::SERIALIZE_BIG_ENDIAN>(groups, {13U}, "w");
#endif

  // The outer array is large, too.
  auto many = offset::vector<group>{};
  many.resize(7000U);
  for (auto i = 0U; i < many.size(); i += 1499U) {
    many[i] = make_group(i * 3U, 2U, i, i / 10U, i % 3U);
  }
  check<mode::NONE>(many, {0U, 5U}, "w+");
#ifndef _WIN32
  check<mode::NONE>(many, {5U}, "w");
#endif
}

// Functions of the user that do something in the middle of a large array.
namespace interrupted {

enum class action { kNone, kThrow, kChecksum, kFlush, kRead };

struct element {
  std::uint64_t id_;
  offset::string text_;
  action action_;
  std::uint32_t fill_{0U};
};

static std::uint64_t sum = 0U;
static std::size_t n_bytes = 0U;

template <typename Ctx>
void serialize(Ctx& c, element const* el, offset_t const pos) {
  cista::serialize(c, &el->text_, pos + cista_member_offset(element, text_));
  switch (el->action_) {
    case action::kNone: break;
    case action::kThrow: throw std::runtime_error{"interrupted"};
    case action::kChecksum: sum = c.t_.checksum(offset_t{0}); break;
    case action::kFlush:
      if constexpr (std::is_same_v<decay_t<decltype(c.t_)>, file>) {
        c.t_.flush();
      }
      break;
    case action::kRead:
      if constexpr (std::is_same_v<decay_t<decltype(c.t_)>, file>) {
        n_bytes = c.t_.content().size();
      }
      break;
  }
}

offset::vector<offset::vector<element>> make(action const a) {
  auto v = offset::vector<offset::vector<element>>{};
  v.resize(3U);
  for (auto i = 0U; i != 3U; ++i) {
    for (auto j = 0U; j != 40000U; ++j) {
      v[i].emplace_back(element{
          j, offset::string{"a text that is not stored in the string itself"},
          action::kNone});
    }
  }
  v[1U][21000U].action_ = a;
  return v;
}

}  // namespace interrupted

// A function of the user can use the file in the meantime, even if it makes
// saving slower.
TEST_CASE("large arrays in a file: the file is used while saving") {
  using namespace interrupted;
  constexpr auto const FILENAME = "file_interrupted.bin";
  for (auto const a :
       {action::kNone, action::kChecksum, action::kFlush, action::kRead}) {
    CAPTURE(static_cast<int>(a));
    auto const v = make(a);
    auto expected = buf<byte_buf>{};
    cista::serialize(expected, v);
    auto const sum_in_memory = sum;
    sum = 0U;
    n_bytes = 0U;
    {
      auto f = file{FILENAME, "w+"};
      cista::serialize(f, v);
    }
    CHECK(is_equal(file{FILENAME, "r"}.content(), expected.buf_));
    if (a == action::kChecksum) {
      CHECK(sum == sum_in_memory);
    } else if (a == action::kRead) {
      CHECK(n_bytes > 40000U * sizeof(element));
    }
  }
  CHECK(std::remove(FILENAME) == 0);
}

// The object can be gone when the file is closed. Only the sanitizers would
// notice that it is still used.
TEST_CASE("large arrays in a file: an exception while saving") {
  using namespace interrupted;
  constexpr auto const FILENAME = "file_exception.bin";
  {
    auto f = file{FILENAME, "w+"};
    {
      auto const v = make(action::kThrow);
      CHECK_THROWS_AS(cista::serialize(f, v), std::runtime_error);
    }
    // What is in the file is not specified, but it can be used again.
    auto const start = f.write("hello", 5U, 1U);
    f.flush();
    auto const b = f.content();
    REQUIRE(b.size() == static_cast<std::size_t>(start) + 5U);
    CHECK(std::memcmp(&b[static_cast<std::size_t>(start)], "hello", 5U) == 0);
  }
  CHECK(std::remove(FILENAME) == 0);
}

#ifdef __linux__
namespace {

// A limit for the size of files has the same effect as a full disk: a write
// stores only a part of its data, and the next one fails.
struct file_size_limit {
  file_size_limit() {
    auto const result = ::getrlimit(RLIMIT_FSIZE, &old_);
    REQUIRE(result == 0);
    handler_ = std::signal(SIGXFSZ, SIG_IGN);
  }
  ~file_size_limit() {
    ::setrlimit(RLIMIT_FSIZE, &old_);
    std::signal(SIGXFSZ, handler_);
  }
  file_size_limit(file_size_limit const&) = delete;
  file_size_limit& operator=(file_size_limit const&) = delete;

  bool set(std::size_t const n) const {
    auto l = old_;
    l.rlim_cur = static_cast<rlim_t>(n);
    return ::setrlimit(RLIMIT_FSIZE, &l) == 0;
  }

  struct rlimit old_{};
  void (*handler_)(int){nullptr};
};

}  // namespace

// Arrays at any position in their page: some are written directly, others are
// copied first.
TEST_CASE("no space left for one array") {
  constexpr auto const FILENAME = "file_no_space_for_array.bin";
  auto const limit = file_size_limit{};
  auto const memory = std::vector<std::uint8_t>(500000U, 0x11U);
  auto const page =
      (4096U - reinterpret_cast<std::uintptr_t>(memory.data()) % 4096U) % 4096U;
  for (auto const offset : {0U, 8U, 16U, 64U, 2048U, 4072U, 4088U}) {
    for (auto const max : {100U, 200000U, 400023U, 400024U}) {
      CAPTURE(offset);
      CAPTURE(max);
      auto f = file{FILENAME, "w+"};
      f.start_caching();
      f.write(memory.data(), 24U, 8U);
      REQUIRE(limit.set(max));
      auto const save = [&]() {
        f.write(&memory[page + offset], 400000U, 8U);
        f.flush();
      };
      if (max < 400024U) {
        CHECK_THROWS_AS(save(), cista_exception);
      } else {
        CHECK_NOTHROW(save());
        CHECK(f.content().size() == 400024U);
      }
      limit.set(1000000U);
    }
  }
  CHECK(std::remove(FILENAME) == 0);
}

TEST_CASE("large arrays in a file: no space left, wherever it happens") {
  using namespace large_arrays;
  constexpr auto const FILENAME = "file_no_space.bin";

  auto const g = make_group(60000U, 3U, 300000U, 10000U, 5U);
  auto const size = cista::serialize(g).size();
  REQUIRE(size > 5000000U);
  auto const space = file_size_limit{};

  auto n_errors = 0U;
  auto n_limits = 0U;
  for (auto limit = std::size_t{1U}; limit < size; limit += size / 23U + 1U) {
    auto f = file{FILENAME, "w+"};
    REQUIRE(space.set(limit));
    try {
      cista::serialize(f, g);
    } catch (cista_exception const&) {
      ++n_errors;
    }
    ++n_limits;
    space.set(size);
  }
  {
    // One byte is missing, then none.
    auto f = file{FILENAME, "w+"};
    REQUIRE(space.set(size - 1U));
    try {
      cista::serialize(f, g);
    } catch (cista_exception const&) {
      ++n_errors;
    }
    ++n_limits;
  }
  {
    auto f = file{FILENAME, "w+"};
    REQUIRE(space.set(size));
    CHECK_NOTHROW(cista::serialize(f, g));
  }

  CHECK(n_errors == n_limits);
  CHECK(std::filesystem::file_size(FILENAME) == size);
  CHECK(std::remove(FILENAME) == 0);
}

// The cache is written before the checksum is computed from the file.
TEST_CASE("no space left for a file with a checksum") {
  constexpr auto const MODE = mode::WITH_INTEGRITY;
  constexpr auto const FILENAME = "file_no_space_checksum.bin";
  auto x = offset::vector<std::uint32_t>{};
  x.resize(10000U, 7U);
  auto const size = cista::serialize<MODE>(x).size();
  auto const space = file_size_limit{};
  for (auto const limit : {std::size_t{1U}, size - 1U, size}) {
    CAPTURE(limit);
    auto f = file{FILENAME, "w+"};
    REQUIRE(space.set(limit));
    if (limit < size) {
      CHECK_THROWS_AS(cista::serialize<MODE>(f, x), cista_exception);
    } else {
      CHECK_NOTHROW(cista::serialize<MODE>(f, x));
    }
  }
  CHECK(std::filesystem::file_size(FILENAME) == size);
  CHECK(std::remove(FILENAME) == 0);
}

TEST_CASE("a checksum needs a file that can be read") {
  constexpr auto const FILENAME = "file_write_only_checksum.bin";
  auto x = offset::vector<std::uint32_t>{};
  x.resize(10U, 7U);
  {
    auto f = file{FILENAME, "w"};
    CHECK_THROWS_AS(cista::serialize<mode::WITH_INTEGRITY>(f, x),
                    cista_exception);
  }
  CHECK(std::remove(FILENAME) == 0);
}
#endif
