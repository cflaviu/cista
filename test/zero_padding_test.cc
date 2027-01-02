#include "doctest.h"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <new>
#include <tuple>
#include <vector>

#ifdef SINGLE_HEADER
#include "cista.h"
#else
#include "cista/containers.h"
#include "cista/serialization.h"
#include "cista/strong.h"
#endif

namespace data = cista::offset;

constexpr auto const kMode = cista::mode::ZERO_PADDING;

namespace zero_padding_test {

// 7 bytes padding after a_ and after c_.
struct plain {
  char a_{1};
  std::int64_t b_{2};
  char c_{3};
};

// Padding inside of a member (p_) and around a container that owns memory.
struct nested {
  std::int16_t x_{1};
  plain p_{};
  data::vector<std::int32_t> v_{};
  char y_{4};
};

// Nothing is left out of cista_members(). MSVC needs to be told: it cannot say
// where the padding is.
struct base {
  auto cista_members() { return std::tie(l_, c_); }
  auto cista_unlisted_members() { return std::tie(); }
  std::int64_t l_{7};
  char c_{5};
};

// Depending on the ABI, z_ and s_ are stored in the padding at the end of base.
struct derived : base {
  auto cista_members() { return std::tie(*static_cast<base*>(this), z_, s_); }
  auto cista_unlisted_members() { return std::tie(); }
  char z_{9};
  cista::strong<std::uint8_t, struct s_tag> s_{11};
};

// Creates a T in memory that was filled with `fill` before, so that all bytes
// not written by the constructor or `init` have this value.
template <typename T, typename Init>
cista::byte_buf serialize_on(int const fill, Init&& init) {
  alignas(T) unsigned char mem[sizeof(T)];
  // volatile: otherwise, the compiler may leave this out, because an object
  // that is created later has no value before.
  auto volatile* const bytes = mem;
  for (auto i = std::size_t{0U}; i != sizeof(T); ++i) {
    bytes[i] = static_cast<unsigned char>(fill);
  }
  auto* el = new (mem) T;
  init(*el);
  auto buf = cista::serialize<kMode>(*el);
  el->~T();
  return buf;
}

// The same value has to give the same bytes, no matter what the unused bytes of
// the original contained.
template <typename T, typename Init>
cista::byte_buf check_same_bytes(Init&& init) {
  auto const a = serialize_on<T>(0xAA, init);
  auto const b = serialize_on<T>(0x55, init);
  CHECK(a == b);
  return a;
}

}  // namespace zero_padding_test

using namespace zero_padding_test;

TEST_CASE("zero padding: structs keep their values") {
  {
    auto buf = check_same_bytes<nested>([](nested& n) { n.v_.push_back(5); });
    auto const* n = cista::deserialize<nested, kMode>(buf);
    CHECK(n->x_ == 1);
    CHECK(n->p_.a_ == 1);
    CHECK(n->p_.b_ == 2);
    CHECK(n->p_.c_ == 3);
    REQUIRE(n->v_.size() == 1U);
    CHECK(n->v_[0] == 5);
    CHECK(n->y_ == 4);
  }

  {  // Zeroing the padding of base must not delete z_ and s_.
    auto buf = check_same_bytes<derived>([](derived&) {});
    auto const* d = cista::deserialize<derived, kMode>(buf);
    CHECK(d->l_ == 7);
    CHECK(d->c_ == 5);
    CHECK(d->z_ == 9);
    CHECK(d->s_.v_ == 11U);
  }
}

TEST_CASE("zero padding: gaps between objects in a reused buffer") {
  // 3 characters, followed by a gap of 5 bytes, because b_ has to start at a
  // multiple of 8.
  struct gap {
    data::vector<char> a_;
    data::vector<std::int64_t> b_;
  };
  auto g = gap{};
  g.a_.resize(3U, 'a');
  g.b_.resize(2U, 1);

  // Fill the buffer with 0xFF: cista::buffer keeps old bytes when it is reused.
  auto buf = cista::buf<cista::buffer>{};
  buf.buf_.resize(1024U);
  std::memset(buf.base(), 0xFF, buf.size());
  buf.reset();
  cista::serialize<kMode>(buf, g);

  // The default buffer (std::vector) sets new bytes to zero.
  auto const expected = cista::serialize<kMode>(g);
  REQUIRE(buf.size() == expected.size());
  CHECK(std::memcmp(buf.base(), expected.data(), expected.size()) == 0);
}

TEST_CASE("zero padding: containers") {
  using tuple_t = cista::tuple<char, std::int64_t, char>;
  using optional_t = cista::optional<std::int64_t>;
  using variant_t = cista::variant<char, std::int64_t>;

  check_same_bytes<data::pair<char, std::int64_t>>([](auto& p) {
    p.first = 1;
    p.second = 2;
  });
  check_same_bytes<tuple_t>([](tuple_t& t) { t = tuple_t{'a', 2, 'b'}; });
  check_same_bytes<data::vector<plain>>([](auto& v) { v.resize(3U); });

  // The storage of an empty optional is not initialized.
  check_same_bytes<optional_t>([](optional_t&) {});
  check_same_bytes<optional_t>([](optional_t& o) { o = std::int64_t{5}; });

  // The active alternative (1 byte) does not fill the storage (8 bytes).
  auto variant_buf =
      check_same_bytes<variant_t>([](variant_t& v) { v = char{1}; });
  auto const* v = cista::deserialize<variant_t, kMode>(variant_buf);
  REQUIRE(v->index() == 0U);
  CHECK(cista::get<char>(*v) == 1);

  // Slots without an entry are not initialized.
  using map_t = data::hash_map<std::int32_t, plain>;
  auto map_buf = check_same_bytes<map_t>([](map_t& m) {
    for (auto i = 0; i != 5; ++i) {
      m[i].b_ = i;
    }
  });
  auto const* m = cista::deserialize<map_t, kMode>(map_buf);
  REQUIRE(m->size() == 5U);
  for (auto i = 0; i != 5; ++i) {
    CHECK(m->at(i).b_ == i);
  }

  // cista_members() of bitvec does not list the size: it has to be kept.
  auto bitvec_buf = check_same_bytes<data::bitvec>([](data::bitvec& b) {
    b.resize(100U);
    b.set(99U, true);
  });
  auto const* b = cista::deserialize<data::bitvec, kMode>(bitvec_buf);
  CHECK(b->size() == 100U);
  CHECK(b->test(99U));
  CHECK(b->count() == 1U);
}

namespace zero_padding_test {

// A number in a struct, or an array of them.
struct range {
  std::size_t offset_, size_, count_;
};

struct small {  // 4 bytes: 1 of them is padding
  std::uint8_t a_;
  std::uint16_t b_;
};
struct small_at_end {  // ends with 7 bytes of padding
  std::uint64_t a_;
  std::uint8_t b_;
};
struct several_gaps {
  std::uint8_t a_;
  std::uint32_t b_;
  std::uint8_t c_;
  std::uint64_t d_;
  std::uint16_t e_;
};
struct with_arrays {  // more than 64 bytes, gaps in the elements of an array
  data::array<std::uint16_t, 3U> a_;
  data::array<small, 5U> b_;
  data::array<std::uint64_t, 6U> c_;
  data::array<std::uint8_t, 9U> d_;
};
struct alignas(16) aligned {  // 12 bytes of padding at the end
  std::uint32_t a_;
};
struct alignas(16) gaps_of_8_bytes {
  std::uint64_t a_;
  alignas(16) std::uint64_t b_;
};
struct alignas(32) large_gaps {  // 24 and 31 bytes
  std::uint64_t a_;
  alignas(32) std::uint8_t b_;
};
struct without_gap {
  std::uint32_t a_, b_;
};

// Every byte of the value is different from 0, and every byte of the padding is
// 0xFF. Then every byte that is saved has to be one of the value, or 0.
template <cista::mode Mode, typename T, std::size_t N>
void check_every_byte(range const (&numbers)[N]) {
  auto const is_big_endian = cista::endian_conversion_necessary<Mode>();
  for (auto const size : {1U, 2U, 3U, 4U, 5U, 17U}) {
    CAPTURE(size);
    auto v = data::vector<T>{};
    v.resize(size);
    std::memset(static_cast<void*>(v.data()), 0xFF, size * sizeof(T));
    auto expected = std::vector<std::uint8_t>(size * sizeof(T), 0U);
    auto const to = reinterpret_cast<std::uint8_t*>(v.data());
    auto x = 0U;
    for (auto i = 0U; i != size; ++i) {
      for (auto const& r : numbers) {
        for (auto k = std::size_t{0U}; k != r.count_; ++k) {
          auto const at = i * sizeof(T) + r.offset_ + k * r.size_;
          for (auto b = std::size_t{0U}; b != r.size_; ++b) {
            x = x % 254U + 1U;
            to[at + b] = static_cast<std::uint8_t>(x);
            expected[at + (is_big_endian ? r.size_ - 1U - b : b)] =
                static_cast<std::uint8_t>(x);
          }
        }
      }
    }
    auto const buf = cista::serialize<Mode>(v);
    REQUIRE(buf.size() >= expected.size());
    CHECK(std::memcmp(buf.data() + buf.size() - expected.size(),
                      expected.data(), expected.size()) == 0);
  }
}

template <cista::mode Mode>
void check_all_types() {
  check_every_byte<Mode, small>({{offsetof(small, a_), 1U, 1U},  //
                                 {offsetof(small, b_), 2U, 1U}});
  check_every_byte<Mode, small_at_end>({{offsetof(small_at_end, a_), 8U, 1U},
                                        {offsetof(small_at_end, b_), 1U, 1U}});
  check_every_byte<Mode, several_gaps>({{offsetof(several_gaps, a_), 1U, 1U},
                                        {offsetof(several_gaps, b_), 4U, 1U},
                                        {offsetof(several_gaps, c_), 1U, 1U},
                                        {offsetof(several_gaps, d_), 8U, 1U},
                                        {offsetof(several_gaps, e_), 2U, 1U}});
  constexpr auto const b = offsetof(with_arrays, b_);
  check_every_byte<Mode, with_arrays>({{offsetof(with_arrays, a_), 2U, 3U},
                                       {b + 0U, 1U, 1U},
                                       {b + 2U, 2U, 1U},
                                       {b + 4U, 1U, 1U},
                                       {b + 6U, 2U, 1U},
                                       {b + 8U, 1U, 1U},
                                       {b + 10U, 2U, 1U},
                                       {b + 12U, 1U, 1U},
                                       {b + 14U, 2U, 1U},
                                       {b + 16U, 1U, 1U},
                                       {b + 18U, 2U, 1U},
                                       {offsetof(with_arrays, c_), 8U, 6U},
                                       {offsetof(with_arrays, d_), 1U, 9U}});
  check_every_byte<Mode, aligned>({{offsetof(aligned, a_), 4U, 1U}});
  check_every_byte<Mode, gaps_of_8_bytes>(
      {{offsetof(gaps_of_8_bytes, a_), 8U, 1U},
       {offsetof(gaps_of_8_bytes, b_), 8U, 1U}});
  check_every_byte<Mode, large_gaps>(
      {{offsetof(large_gaps, a_), 8U, 1U}, {offsetof(large_gaps, b_), 1U, 1U}});
  check_every_byte<Mode, without_gap>({{offsetof(without_gap, a_), 4U, 1U},
                                       {offsetof(without_gap, b_), 4U, 1U}});
}

}  // namespace zero_padding_test

TEST_CASE("zero padding: every byte of several layouts") {
  check_all_types<kMode>();
  check_all_types<kMode | cista::mode::SERIALIZE_BIG_ENDIAN>();
}
