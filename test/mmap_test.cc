#ifdef __linux__
#include <csignal>

#include <sys/resource.h>
#endif

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "doctest.h"

#ifdef SINGLE_HEADER
#include "cista.h"
#else
#include "cista/containers/mmap_vec.h"
#include "cista/containers/string.h"
#include "cista/containers/vector.h"
#include "cista/mmap.h"
#include "cista/serialization.h"
#include "cista/targets/file.h"
#endif

TEST_CASE("mmap copy on write preserves the backing file") {
  constexpr auto const FILENAME = "mmap_copy_on_write.bin";
  auto const original = std::string(32769U, 'a');

  std::remove(FILENAME);
  {
    cista::file f{FILENAME, "w+"};
    f.write(original.data(), original.size(), 1U);
  }
  auto const checksum = cista::file{FILENAME, "r"}.checksum();

  for (auto const read_only : {false, true}) {
    if (read_only) {
      std::filesystem::permissions(FILENAME,
                                   std::filesystem::perms::owner_read);
    }

    {
      auto mapped =
          cista::mmap{FILENAME, cista::mmap::protection::COPY_ON_WRITE};
      REQUIRE(mapped.size() == original.size());
      CHECK(mapped.view() == original);
      mapped[0] = 'b';
      mapped.data()[16384U] = 'c';
      mapped[mapped.size() - 1U] = 'd';
      CHECK(mapped[0] == 'b');
      CHECK(mapped[16384U] == 'c');
      CHECK(mapped[mapped.size() - 1U] == 'd');
      CHECK(cista::file{FILENAME, "r"}.checksum() == checksum);

      mapped.sync();
      CHECK(cista::file{FILENAME, "r"}.checksum() == checksum);

      auto independent =
          cista::mmap{FILENAME, cista::mmap::protection::COPY_ON_WRITE};
      CHECK(independent.view() == original);
      independent[0] = 'e';
      CHECK(mapped[0] == 'b');

      auto moved = std::move(mapped);
      CHECK(moved[0] == 'b');
      CHECK(moved[16384U] == 'c');
      CHECK(moved[moved.size() - 1U] == 'd');
    }

    CHECK(cista::file{FILENAME, "r"}.checksum() == checksum);
    CHECK(cista::file{FILENAME, "r"}.size() == original.size());
  }

  std::filesystem::permissions(FILENAME, std::filesystem::perms::owner_write,
                               std::filesystem::perm_options::add);
  CHECK(std::remove(FILENAME) == 0);
}

TEST_CASE("mmap copy on write rejects resize and reserve") {
  constexpr auto const FILENAME = "mmap_copy_on_write_resize.bin";

  std::remove(FILENAME);
  for (auto const& original : {std::string{}, std::string{"file data"}}) {
    {
      cista::file f{FILENAME, "w+"};
      f.write(original.data(), original.size(), 1U);
    }
    auto const checksum = cista::file{FILENAME, "r"}.checksum();

    {
      auto mapped =
          cista::mmap{FILENAME, cista::mmap::protection::COPY_ON_WRITE};
      for (auto const size :
           {std::size_t{0U}, original.size(), original.size() + 1U}) {
        CHECK_THROWS_AS(mapped.resize(size), cista::cista_exception);
        CHECK_THROWS_AS(mapped.reserve(size), cista::cista_exception);
        CHECK(mapped.size() == original.size());
      }
      mapped.sync();
      CHECK(cista::file{FILENAME, "r"}.checksum() == checksum);
    }

    CHECK(cista::file{FILENAME, "r"}.checksum() == checksum);
    CHECK(cista::file{FILENAME, "r"}.size() == original.size());
  }

  CHECK(std::remove(FILENAME) == 0);
}

#if defined(__linux__)
// Scenario: a writable mapping grows to 1 MiB and then shrinks to 1 byte, so
// the mapping stays 1 MiB large while only 1 byte is used. The destructor has
// to unmap all of it (not only the used byte, which would leave the tail
// mapped until exit and keep the file alive after it is removed) and truncate
// the file to the used size.
TEST_CASE("mmap destructor unmaps the whole mapping") {
  constexpr auto const FILENAME = "mmap_unmap_whole_mapping.bin";

  std::remove(FILENAME);
  {
    auto mapped = cista::mmap{FILENAME, cista::mmap::protection::WRITE};
    mapped.resize(1U << 20U);
    mapped.resize(1U);
  }

  // The file is truncated to the used size.
  CHECK(cista::file{FILENAME, "r"}.size() == 1U);

  // No mapping of the file is left: /proc/self/maps lists every mapped file
  // with its canonical path.
  auto const path = std::filesystem::canonical(FILENAME).string();
  auto maps = std::ifstream{"/proc/self/maps"};
  auto line = std::string{};
  auto still_mapped = false;
  while (std::getline(maps, line)) {
    still_mapped = still_mapped || line.find(path) != std::string::npos;
  }
  CHECK(!still_mapped);

  CHECK(std::remove(FILENAME) == 0);
}
#endif

// Growing maps the file again, usually at another address. The added value is
// an element of the vector itself, so it must be read before that happens.
TEST_CASE("mmap_vec add an own element") {
  constexpr auto const FILENAME = "mmap_vec_own_element.bin";

  std::remove(FILENAME);
  {
    auto v = cista::mmap_vec<unsigned>{
        cista::mmap{FILENAME, cista::mmap::protection::WRITE}};
    v.push_back(7U);
    v.push_back(8U);

    // 2 + 3 * 5,000 elements: the mapping grows many times, also beyond a page.
    for (auto i = 0U; i != 5000U; ++i) {
      v.push_back(v[0U]);
      v.emplace_back(v[0U]);
      v.insert(v.end(), v[0U]);
    }

    CHECK(v.size() == 15002U);
    CHECK(v[1U] == 8U);
    auto n_sevens = 0U;
    for (auto const x : v) {
      n_sevens += x == 7U ? 1U : 0U;
    }
    CHECK(n_sevens == 15001U);
  }
  CHECK(std::remove(FILENAME) == 0);
}

// insert returns the position of the (first) new element, not the one behind.
TEST_CASE("mmap_vec insert returns the inserted element") {
  constexpr auto const FILENAME = "mmap_vec_insert.bin";

  std::remove(FILENAME);
  {
    auto v = cista::mmap_vec<unsigned>{
        cista::mmap{FILENAME, cista::mmap::protection::WRITE}};
    v.push_back(1U);
    v.push_back(2U);
    v.push_back(3U);

    // One element: 1 9 2 3
    auto* it = v.insert(v.begin() + 1, 9U);
    CHECK(std::distance(v.begin(), it) == 1);
    CHECK(*it == 9U);

    // Two elements from input iterators: 1 5 6 9 2 3
    auto in = std::istringstream{"5 6"};
    it = v.insert(v.begin() + 1, std::istream_iterator<unsigned>{in},
                  std::istream_iterator<unsigned>{});
    CHECK(std::distance(v.begin(), it) == 1);
    CHECK(*it == 5U);

    CHECK(std::vector<unsigned>(v.begin(), v.end()) ==
          std::vector<unsigned>{1U, 5U, 6U, 9U, 2U, 3U});
  }
  CHECK(std::remove(FILENAME) == 0);
}

// reserve only prepares memory. The file must contain the used elements when
// the vector is closed, not the reserved ones.
TEST_CASE("mmap_vec reserve does not change the size of the file") {
  constexpr auto const FILENAME = "mmap_vec_reserve.bin";

  std::remove(FILENAME);
  {
    auto v = cista::mmap_vec<unsigned>{
        cista::mmap{FILENAME, cista::mmap::protection::WRITE}};
    v.push_back(7U);
    v.push_back(8U);

    // More than a page, so that the file is mapped again.
    v.reserve(5000U);
    CHECK(v.size() == 2U);

    // Reserving less than the size must not remove elements.
    v.reserve(1U);
    CHECK(v.size() == 2U);
  }
  CHECK(cista::file{FILENAME, "r"}.size() == 2U * sizeof(unsigned));

  // Elements added after reserve, in all possible ways, are in the file, too.
  {
    auto v = cista::mmap_vec<unsigned>{
        cista::mmap{FILENAME, cista::mmap::protection::MODIFY}};
    CHECK(v.size() == 2U);
    v.reserve(5000U);
    v.push_back(9U);
    v.emplace_back(10U);
    v.insert(v.end(), 11U);
    auto const more = std::vector<unsigned>{12U, 13U};
    v.insert(v.end(), more.begin(), more.end());
    auto in = std::istringstream{"14 15"};
    v.insert(v.end(), std::istream_iterator<unsigned>{in},
             std::istream_iterator<unsigned>{});
  }
  {
    auto const v = cista::mmap_vec<unsigned>{
        cista::mmap{FILENAME, cista::mmap::protection::READ}};
    CHECK(std::vector<unsigned>(v.begin(), v.end()) ==
          std::vector<unsigned>{7U, 8U, 9U, 10U, 11U, 12U, 13U, 14U, 15U});
  }
  CHECK(std::remove(FILENAME) == 0);
}

// A vector with an 8 bit size type can have 255 elements. Adding more must
// throw before the file is resized: a size that starts at 0 again cuts off the
// file.
TEST_CASE("mmap_vec throws if the size type is exhausted") {
  using vec_t = cista::basic_mmap_vec<std::uint16_t, std::uint8_t>;
  constexpr auto const FILENAME = "mmap_vec_exhausted.bin";
  auto const open = [&]() {
    return vec_t{cista::mmap{FILENAME, cista::mmap::protection::MODIFY}};
  };
  auto const write_elements = [&](std::size_t const n) {
    auto m = cista::mmap{FILENAME, cista::mmap::protection::WRITE};
    m.resize(n * sizeof(std::uint16_t));
    std::memset(m.data(), 1, m.size());
  };

  // 253 elements: there is space for exactly two more.
  write_elements(253U);
  {
    auto v = open();
    auto const three = std::vector<std::uint16_t>{7U, 8U, 9U};
    CHECK_THROWS(v.insert(v.end(), three.begin(), three.end()));
    CHECK(v.size() == 253U);

    v.insert(v.end(), three.begin(), three.begin() + 2);
    CHECK(v.size() == 255U);

    CHECK_THROWS(v.push_back(9U));
    CHECK_THROWS(v.emplace_back(std::uint16_t{9U}));
    CHECK_THROWS(v.insert(v.end(), std::uint16_t{9U}));
    CHECK_THROWS(v.insert(v.end(), three.begin(), three.begin() + 1));
    auto in = std::istringstream{"9"};
    CHECK_THROWS(v.insert(v.end(), std::istream_iterator<std::uint16_t>{in},
                          std::istream_iterator<std::uint16_t>{}));
    CHECK(v.size() == 255U);
  }

  // Everything that was added before is still in the file.
  CHECK(std::filesystem::file_size(FILENAME) == 255U * sizeof(std::uint16_t));
  {
    auto const v = open();
    CHECK(v.size() == 255U);
    CHECK(v[0U] == 0x0101U);
    CHECK(v[253U] == 7U);
    CHECK(v[254U] == 8U);
  }

  // A file with 256 elements can't be opened and isn't changed.
  write_elements(256U);
  CHECK_THROWS(open());
  CHECK(std::filesystem::file_size(FILENAME) == 256U * sizeof(std::uint16_t));

  CHECK(std::remove(FILENAME) == 0);
}

// The mapping has a size of 8 bytes (next power of two), 5 are used. The
// assignment has to close the old file: its size is 5 afterwards and it can be
// removed (Windows: only if it is not open anymore).
TEST_CASE("mmap move assignment closes the old file") {
  constexpr auto const A = "mmap_move_assign_a.bin";
  constexpr auto const B = "mmap_move_assign_b.bin";

  {
    auto a = cista::mmap{A, cista::mmap::protection::WRITE};
    a.resize(5U);
    std::memcpy(a.data(), "aaaaa", 5U);

    auto b = cista::mmap{B, cista::mmap::protection::WRITE};
    b.resize(3U);
    std::memcpy(b.data(), "bbb", 3U);

    a = std::move(b);
    CHECK(std::filesystem::file_size(A) == 5U);
    CHECK(std::remove(A) == 0);
    CHECK(a.view() == "bbb");

    // Moving a mapping to itself keeps it.
    auto& same = a;
    a = std::move(same);
    CHECK(a.view() == "bbb");
  }

  CHECK(std::filesystem::file_size(B) == 3U);
  CHECK(std::remove(B) == 0);
}

// The same with the vector that uses the mapping.
TEST_CASE("mmap_vec move assignment closes the old file") {
  constexpr auto const A = "mmap_vec_move_assign_a.bin";
  constexpr auto const B = "mmap_vec_move_assign_b.bin";

  {
    auto a = cista::mmap_vec<std::uint32_t>{cista::mmap{A}};
    for (auto const x : {1U, 2U, 3U}) {
      a.push_back(x);
    }

    a = cista::mmap_vec<std::uint32_t>{cista::mmap{B}};
    CHECK(std::filesystem::file_size(A) == 3U * sizeof(std::uint32_t));
    a.push_back(4U);
    CHECK(a.size() == 1U);
    CHECK(a[0U] == 4U);
  }

  CHECK(std::filesystem::file_size(B) == sizeof(std::uint32_t));
  CHECK(std::remove(A) == 0);
  CHECK(std::remove(B) == 0);
}

// The destructor does not write to the disk. For a file that is already closed,
// another mapping can do that.
TEST_CASE("mmap: sync a file that has been closed") {
  constexpr auto const FILENAME = "mmap_sync_later.bin";
  auto const content = std::string(100'001U, 'x');
  {
    auto m = cista::mmap{FILENAME};
    m.resize(content.size());
    std::memcpy(m.data(), content.data(), content.size());
  }
  {
    auto m = cista::mmap{FILENAME, cista::mmap::protection::MODIFY};
    CHECK_NOTHROW(m.sync());
    CHECK(m.view() == content);
  }
  CHECK(std::filesystem::file_size(FILENAME) == content.size());
  CHECK(std::remove(FILENAME) == 0);
}

// When the mapping is destroyed, the file has its final size and content.
// Nobody has to call sync() to read it. The sizes are below, at and above those
// at which the mapping grows.
TEST_CASE("mmap: the file is complete when the mapping is destroyed") {
  namespace data = cista::offset;
  constexpr auto const FILENAME = "mmap_complete_file.bin";

  for (auto const n : {0U, 1U, 100U, 509U, 510U, 511U, 5'000U, 200'000U}) {
    for (auto const calls_sync : {false, true}) {
      CAPTURE(n);
      CAPTURE(calls_sync);
      struct serialize_me {
        data::vector<std::uint64_t> numbers_;
        data::vector<data::string> names_;
      } x;
      for (auto i = 0U; i != n; ++i) {
        x.numbers_.push_back(i * 7ULL);
      }
      x.names_.resize(n % 1'000U, "a name that is not stored in the string");
      auto const expected = cista::serialize(x);
      {
        auto m = cista::buf<cista::mmap>{cista::mmap{FILENAME}};
        cista::serialize(m, x);
        if (calls_sync) {
          m.buf_.sync();
        }
      }
      auto const content = cista::file{FILENAME, "r"}.content();
      REQUIRE(content.size() == expected.size());
      CHECK(std::memcmp(content.data(), expected.data(), expected.size()) == 0);

      auto const m = cista::mmap{FILENAME, cista::mmap::protection::READ};
      auto const* const loaded = cista::deserialize<serialize_me>(m.view());
      CHECK(loaded->numbers_ == x.numbers_);
      CHECK(loaded->names_ == x.names_);
    }
  }

  CHECK(std::remove(FILENAME) == 0);
}

namespace append_to_mapping {

namespace data = cista::offset;

// On Windows, a file cannot have a gap of 16 bytes or more.
#ifdef _WIN32
constexpr auto const kLargeAlignment = std::size_t{16U};
#else
constexpr auto const kLargeAlignment = std::size_t{64U};
#endif

struct alignas(kLargeAlignment) large_alignment {
  std::uint64_t a_, b_, c_, d_, e_, f_, g_, h_;
};

struct item {
  std::uint64_t id_;
};

// Everything that is saved in its own way: vectors with and without offsets in
// them, pointers forward and backward, and a large alignment.
struct content {
  data::ptr<item> to_last_;
  data::vector<std::uint8_t> bytes_;
  data::vector<data::string> names_;
  data::vector<data::unique_ptr<large_alignment>> aligned_;
  data::vector<data::unique_ptr<item>> items_;
  data::vector<data::ptr<item>> ptrs_;
  data::hash_map<std::uint32_t, data::vector<std::uint32_t>> map_;
};

void fill(content& x, unsigned const n) {
  for (auto i = 0U; i != n; ++i) {
    x.bytes_.push_back(static_cast<std::uint8_t>(i));
    x.names_.emplace_back("a name that is not stored in the string");
    x.items_.emplace_back(data::make_unique<item>(item{i}));
    if (i % 100U == 0U) {
      x.aligned_.emplace_back(data::make_unique<large_alignment>(
          large_alignment{i, 1U, 2U, 3U, 4U, 5U, 6U, 7U}));
      x.map_[i].resize(i % 7U, i);
    }
  }
  for (auto i = 0U; i != n; ++i) {
    x.ptrs_.emplace_back(x.items_[(i * 7U) % n].get());
  }
  x.to_last_ = n == 0U ? nullptr : x.items_.back().get();
}

std::string content_of(char const* const path) {
  auto const b = cista::file{path, "r"}.content();
  return {b.begin(), b.end()};
}

void create(char const* const path, std::string const& s) {
  auto f = cista::file{path, "w+"};
  f.write(s.data(), s.size(), 1U);
}

// What a file contains after saving x behind other content.
template <cista::mode Mode>
std::string expected_file(std::string const& before, content const& x) {
  constexpr auto const FILENAME = "mmap_append_expected.bin";
  create(FILENAME, before);
  {
    auto f = cista::file{FILENAME, "r+"};
    cista::serialize<Mode>(f, x);
  }
  auto result = content_of(FILENAME);
  std::remove(FILENAME);
  return result;
}

}  // namespace append_to_mapping

// A mapping without unused space has to grow, so its file can be written
// instead. What is already in the file must not matter.
TEST_CASE("mmap: save behind other content") {
  using namespace append_to_mapping;
  constexpr auto const MODE =
      cista::mode::WITH_INTEGRITY | cista::mode::ZERO_PADDING;
  constexpr auto const FILENAME = "mmap_append.bin";

  for (auto const n : {0U, 1U, 300U, 20'000U}) {
    auto x = content{};
    fill(x, n);
    for (auto const n_before : {0U, 1U, 63U, 4'096U, 5'000U, 300'001U}) {
      CAPTURE(n);
      CAPTURE(n_before);
      auto const before = std::string(n_before, 'b');
      auto const once = expected_file<MODE>(before, x);
      auto const twice = expected_file<MODE>(once, x);

      for (auto const has_space : {false, true}) {
        CAPTURE(has_space);
        create(FILENAME, before);
        {
          auto m = cista::buf<cista::mmap>{
              cista::mmap{FILENAME, cista::mmap::protection::MODIFY}};
          if (has_space) {
            m.buf_.reserve(n_before + 1U);
          }
          // Changes that only the mapping has seen.
          if (n_before != 0U) {
            m.buf_[0U] = 'c';
            m.buf_[n_before - 1U] = 'd';
          }
          cista::serialize<MODE>(m, x);
          REQUIRE(m.size() == once.size());
          if (n_before != 0U) {
            CHECK(m.buf_[0U] == (n_before == 1U ? 'd' : 'c'));
            CHECK(m.buf_[n_before - 1U] == 'd');
            m.buf_[0U] = 'b';
            m.buf_[n_before - 1U] = 'b';
          }
          CHECK(m.buf_.view() == once);

          cista::serialize<MODE>(m, x);
          REQUIRE(m.size() == twice.size());
          CHECK(m.buf_.view() == twice);

          // The mapping can still be changed and resized.
          m.buf_.resize(twice.size() + 3U);
          std::memcpy(m.buf_.data() + twice.size(), "end", 3U);
        }
        CHECK(content_of(FILENAME) == twice + "end");
      }
    }
  }

  CHECK(std::remove(FILENAME) == 0);
}

// Whoever has a mapping with enough space can keep pointers into it.
TEST_CASE("mmap: saving into reserved space does not move the mapping") {
  using namespace append_to_mapping;
  constexpr auto const FILENAME = "mmap_append_reserved.bin";
  {
    auto x = content{};
    fill(x, 100U);
    auto m = cista::buf<cista::mmap>{cista::mmap{FILENAME}};
    m.reserve(1U << 20U);
    auto const* const base = m.buf_.data();
    cista::serialize(m, x);
    cista::serialize(m, x);
    CHECK(m.buf_.data() == base);

    m.reset();
    cista::serialize(m, x);
    CHECK(m.buf_.data() == base);
    CHECK(m.buf_.view() == expected_file<cista::mode::NONE>("", x));
  }
  CHECK(std::remove(FILENAME) == 0);
}

TEST_CASE("mmap: save to a temporary file") {
  using namespace append_to_mapping;
  auto x = content{};
  fill(x, 1'000U);
  auto m = cista::buf<cista::mmap>{
      cista::mmap{".", cista::mmap::protection::TMPFILE}};
  cista::serialize(m, x);
  auto const& y = *cista::deserialize<content>(m.buf_);
  CHECK(y.names_ == x.names_);
  CHECK(y.to_last_->id_ == 999U);
}

TEST_CASE("mmap: nothing is saved to a mapping for reading") {
  using namespace append_to_mapping;
  constexpr auto const FILENAME = "mmap_append_read_only.bin";
  auto x = content{};
  fill(x, 10U);
  for (auto const& before : {std::string{}, std::string{"before"}}) {
    create(FILENAME, before);
    for (auto const prot : {cista::mmap::protection::READ,
                            cista::mmap::protection::COPY_ON_WRITE}) {
      auto m = cista::buf<cista::mmap>{cista::mmap{FILENAME, prot}};
      CHECK_THROWS_AS(cista::serialize(m, x), cista::cista_exception);
      CHECK(m.buf_.view() == before);
    }
    CHECK(content_of(FILENAME) == before);
  }
  CHECK(std::remove(FILENAME) == 0);
}

// A function for mappings is still called with a mapping.
namespace append_to_mapping {

struct for_mappings {
  std::uint32_t x_{1U};
};

template <cista::mode Mode>
void serialize(cista::serialization_context<cista::buf<cista::mmap>, Mode>& c,
               for_mappings const* const x, cista::offset_t const pos) {
  c.write(pos, x->x_ + 1U);
}

struct holds_for_mappings {
  data::vector<for_mappings> v_;
};

}  // namespace append_to_mapping

TEST_CASE("mmap: functions of the user for mappings") {
  using namespace append_to_mapping;
  constexpr auto const FILENAME = "mmap_append_own_function.bin";
  {
    auto x = holds_for_mappings{};
    x.v_.resize(3U);
    auto m = cista::buf<cista::mmap>{cista::mmap{FILENAME}};
    cista::serialize(m, x);
    std::uint32_t last{};
    REQUIRE(m.size() >= sizeof(last));
    std::memcpy(&last, m.buf_.end() - sizeof(last), sizeof(last));
    CHECK(last == 2U);
  }
  CHECK(std::remove(FILENAME) == 0);
}

#ifdef __linux__
// If there is no space, the file keeps what it had. If the engine saves to the
// file, nothing is added either. A limit for the size of files has the same
// effect as a full disk.
TEST_CASE("mmap: no space left while saving") {
  using namespace append_to_mapping;
  constexpr auto const MODE =
      cista::mode::WITH_INTEGRITY | cista::mode::ZERO_PADDING;
  constexpr auto const FILENAME = "mmap_append_no_space.bin";

  struct rlimit old{};
  auto const has_limit = ::getrlimit(RLIMIT_FSIZE, &old) == 0;
  REQUIRE(has_limit);
  auto* const handler = std::signal(SIGXFSZ, SIG_IGN);
  auto const set_limit = [&](std::size_t const n) {
    auto l = old;
    l.rlim_cur = static_cast<rlim_t>(n);
    return ::setrlimit(RLIMIT_FSIZE, &l) == 0;
  };

  // Larger than the cache: the error can come long before the end.
  auto x = content{};
  fill(x, 60'000U);
  auto other = content{};
  fill(other, 1'234U);
  for (auto const& before : {std::string{}, std::string(5'000U, 'b')}) {
    auto const expected = expected_file<MODE>(before, x);
    auto const other_expected = expected_file<MODE>(before, other);
    // The last one has space for the file, but not for the larger mapping.
    for (auto const limit : {before.size() + 1U, before.size() + 2U,
                             expected.size() / 2U, expected.size() / 2U + 1U,
                             expected.size() - 1U, expected.size() + 1U}) {
      CAPTURE(before.size());
      CAPTURE(limit);
      create(FILENAME, before);
      {
        auto m = cista::buf<cista::mmap>{
            cista::mmap{FILENAME, cista::mmap::protection::MODIFY}};
        auto const is_set = set_limit(limit);
        CHECK_THROWS_AS(cista::serialize<MODE>(m, x), cista::cista_exception);
        ::setrlimit(RLIMIT_FSIZE, &old);
        REQUIRE(is_set);
#if CISTA_HAS_REFLECTION && !defined(CISTA_NO_DIRECT_SAVE)
        CHECK(m.size() == before.size());
        if (limit < expected.size()) {
          // The mapping can still be used.
          CHECK(m.buf_.view() == before);
          if (limit % 2U == 0U) {
            cista::serialize<MODE>(m, other);
            CHECK(m.buf_.view() == other_expected);
            m.buf_.resize(before.size());
          }
        }
#endif
      }
      auto const after = content_of(FILENAME);
#if CISTA_HAS_REFLECTION && !defined(CISTA_NO_DIRECT_SAVE)
      CHECK(after.size() == before.size());
#endif
      CHECK(after.compare(0U, before.size(), before) == 0);
    }
  }

  ::setrlimit(RLIMIT_FSIZE, &old);
  std::signal(SIGXFSZ, handler);
  CHECK(std::remove(FILENAME) == 0);
}
#endif
