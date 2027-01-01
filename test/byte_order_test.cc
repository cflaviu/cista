// With reflection on x86-64, the elements of a vector get their other byte
// order in blocks of 32 bytes, if they consist of nothing but numbers. Their
// padding is cleared in the same way. For a target that Cista does not know,
// they are converted one by one. The bytes have to be the same.

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <algorithm>
#include <array>
#include <random>
#include <type_traits>
#include <vector>

#include "doctest.h"

#ifdef SINGLE_HEADER
#include "cista.h"
#else
#include "cista/containers.h"
#include "cista/serialization.h"
#endif

using cista::mode;
using cista::offset_t;

namespace byte_order_test {

enum class color : std::uint32_t { red, green };
enum class small : std::uint8_t { a, b };
using strong_id = cista::strong<std::uint32_t, struct id_>;
using strong_factor = cista::strong<double, struct factor_>;

struct inner {
  std::uint16_t a_;
  std::uint16_t b_;
  std::uint32_t c_;
};

// 40 bytes, without padding.
struct mixed {
  std::uint64_t a_;
  std::uint32_t b_;
  float c_;
  std::uint16_t d_;
  std::uint8_t e_, f_;
  inner g_;
  color h_;
  strong_id i_;
};

#if CISTA_HAS_REFLECTION
struct arrays {
  std::uint16_t a_[3];
  std::array<inner, 2> b_;
  std::uint8_t c_[5];
  small d_;
  std::int32_t e_[2][3];
  strong_factor f_;
};

struct with_bool {
  std::uint32_t a_;
  bool b_;
  std::uint8_t c_[3];
};

struct large {  // no permutation
  std::uint64_t a_[300];
};

struct base {
  std::uint32_t a_{0U};
  std::uint8_t b_{0U};
};

// c_ and d_ are in the padding of the base class, one byte is left.
struct[[= cista::attr::reflect]] with_base : base {
  std::uint8_t c_{0U}, d_{0U};
  std::uint64_t e_{0U};
};
static_assert(std::meta::offset_of(^^with_base::c_).bytes == 5);

struct padded_arrays {
  base a_[3];
  std::array<base, 2> b_;
  long double c_;
  std::uint16_t d_;
};
#endif

struct three_ints {  // 12 bytes: 96 bytes are the first whole blocks
  std::uint32_t a_, b_, c_;
};

struct three_shorts {
  std::uint16_t a_, b_, c_;
};

struct with_padding {
  std::uint8_t a_;
  std::uint64_t b_;
  std::uint16_t c_;
};

union number {
  std::uint32_t int_;
  float float_;
};

// Nobody knows which member of a union is active: it is copied as it is.
struct with_union {
  std::uint32_t a_;
  number b_;
};

struct own_function {
  std::uint32_t a_, b_;
};

// Only for one byte order.
template <typename Target>
void serialize(
    cista::serialization_context<Target, mode::SERIALIZE_BIG_ENDIAN>& c,
    own_function const* const x, offset_t const pos) {
  c.write(pos + cista_member_offset(own_function, a_), x->b_);
  c.write(pos + cista_member_offset(own_function, b_), x->a_);
}

// A target that Cista does not know.
struct other_target : cista::buf<cista::byte_buf> {};

using save_t = cista::serialization_context<cista::buf<cista::byte_buf>,
                                            mode::SERIALIZE_BIG_ENDIAN>;
using load_t = cista::deserialization_context<mode::SERIALIZE_BIG_ENDIAN>;

#if CISTA_HAS_REFLECTION && defined(__x86_64__) && \
    !defined(CISTA_NO_BYTE_PERMUTATION)
template <typename T>
constexpr bool both_reorder_v = cista::detail::ser_only_converts<save_t, T>() &&
                                cista::detail::des_only_reorders<load_t, T>();
template <typename T>
constexpr bool none_reorders_v =
    !cista::detail::ser_only_converts<save_t, T>() &&
    !cista::detail::des_only_reorders<load_t, T>();

static_assert(both_reorder_v<std::uint16_t> && both_reorder_v<std::int32_t> &&
              both_reorder_v<std::uint64_t> && both_reorder_v<float> &&
              both_reorder_v<double> && both_reorder_v<color> &&
              both_reorder_v<strong_id> && both_reorder_v<strong_factor>);
static_assert(both_reorder_v<mixed> && both_reorder_v<arrays> &&
              both_reorder_v<three_ints> && both_reorder_v<three_shorts> &&
              both_reorder_v<with_padding> && both_reorder_v<with_union>);
// A number crosses the border between two times 16 bytes.
struct [[gnu::packed]] packed {
  std::uint32_t a_;
  std::uint16_t b_;
};
static_assert(none_reorders_v<packed>);
static_assert(none_reorders_v<large> &&
              none_reorders_v<cista::offset::string> &&
              none_reorders_v<cista::offset::ptr<int>> &&
              none_reorders_v<cista::optional<std::uint32_t>> &&
              none_reorders_v<cista::pair<std::uint32_t, std::uint32_t>>);
static_assert(cista::detail::ser_only_converts<save_t, with_bool>());
static_assert(!cista::detail::des_only_reorders<load_t, with_bool>());
static_assert(!cista::detail::ser_only_converts<save_t, own_function>());

// Clearing the padding, alone and together with the other byte order. Nothing
// has to be done for a struct without padding.
template <mode Mode, typename T>
constexpr bool converts_v = cista::detail::ser_only_converts<
    cista::serialization_context<cista::buf<cista::byte_buf>, Mode>, T>();
static_assert(
    converts_v<mode::ZERO_PADDING, with_padding> &&
    converts_v<mode::ZERO_PADDING, with_base> &&
    converts_v<mode::ZERO_PADDING, padded_arrays> &&
    converts_v<mode::ZERO_PADDING | mode::SERIALIZE_BIG_ENDIAN, with_padding> &&
    converts_v<mode::ZERO_PADDING | mode::SERIALIZE_BIG_ENDIAN, mixed>);
static_assert(!converts_v<mode::ZERO_PADDING, cista::optional<std::uint32_t>> &&
              !converts_v<mode::ZERO_PADDING, cista::offset::string> &&
              !converts_v<mode::ZERO_PADDING, large>);

// The other byte order is not needed, or it has already been converted.
static_assert(!cista::detail::ser_only_converts<
              cista::serialization_context<cista::buf<>, mode::NONE>, mixed>());
static_assert(!cista::detail::des_only_reorders<
              cista::deserialization_context<mode::NONE>, mixed>());
static_assert(!cista::detail::des_only_reorders<
              cista::deserialization_context<mode::SERIALIZE_BIG_ENDIAN |
                                             mode::_PHASE_II>,
              mixed>());
#endif

template <typename T>
void fill_with_random_bytes(T& x) {
  static_assert(std::is_trivially_copyable_v<T>);
  static auto rng = std::mt19937{7U};
  auto bytes = std::array<std::uint8_t, sizeof(T)>{};
  std::generate(begin(bytes), end(bytes),
                [&]() { return static_cast<std::uint8_t>(rng()); });
  std::memcpy(static_cast<void*>(&x), bytes.data(), bytes.size());
}

#if CISTA_HAS_REFLECTION
void fill_with_random_bytes(with_bool& x) {
  static auto i = 0U;
  ++i;
  x = {i * 1234567U, i % 2U == 0U, {1U, 2U, 3U}};
}
#endif

template <typename Vector, mode Mode>
void check_vector() {
  using T = typename Vector::value_type;
  // Up to several times the first whole blocks, and what remains.
  for (auto n = 0U; n < 400U / std::min(sizeof(T), std::size_t{40U}) + 2U;
       ++n) {
    CAPTURE(n);
    auto x = Vector{};
    x.resize(n);
    for (auto& el : x) {
      fill_with_random_bytes(el);
    }

    auto in_blocks = cista::buf<cista::byte_buf>{};
    auto one_by_one = other_target{};
    cista::serialize<Mode>(in_blocks, x);
    cista::serialize<Mode>(one_by_one, x);
    CHECK(in_blocks.buf_ == one_by_one.buf_);
    CHECK(cista::serialize<Mode>(x) == one_by_one.buf_);

    auto const& y = *cista::deserialize<Vector, Mode>(in_blocks.buf_);
    REQUIRE(y.size() == n);
    if constexpr (!cista::is_mode_enabled(Mode, mode::ZERO_PADDING)) {
      CHECK((n == 0U || std::memcmp(static_cast<void const*>(y.begin()),
                                    static_cast<void const*>(x.begin()),
                                    n * sizeof(T)) == 0));
    }
  }
}

template <typename T>
void check_elements() {
  constexpr auto const kMode = mode::SERIALIZE_BIG_ENDIAN;
  check_vector<cista::offset::vector<T>, kMode>();
#ifndef CISTA_TEST_NO_RAW_SERIALIZATION
  check_vector<cista::raw::vector<T>, kMode>();
#endif
  check_vector<cista::offset::vector<T>, kMode | mode::UNCHECKED>();
  check_vector<cista::offset::vector<T>, mode::ZERO_PADDING>();
  check_vector<cista::offset::vector<T>, kMode | mode::ZERO_PADDING>();
}

}  // namespace byte_order_test

using namespace byte_order_test;

TEST_CASE("byte order: vectors of numbers") {
  check_elements<std::uint8_t>();
  check_elements<std::uint16_t>();
  check_elements<std::uint32_t>();
  check_elements<std::uint64_t>();
  check_elements<float>();
  check_elements<double>();
  check_elements<color>();
  check_elements<strong_id>();
  check_elements<strong_factor>();
}

TEST_CASE("byte order: vectors of structs") {
  check_elements<inner>();
  check_elements<mixed>();
  check_elements<three_ints>();
  check_elements<three_shorts>();
  check_elements<with_padding>();
  check_elements<with_union>();
}

#if CISTA_HAS_REFLECTION
TEST_CASE("byte order: structs with arrays") {
  check_elements<arrays>();
  check_elements<with_bool>();
  check_elements<large>();
  check_elements<base>();
  check_elements<with_base>();
  check_elements<padded_arrays>();
}

TEST_CASE("byte order: a value that is not valid") {
  auto x = cista::offset::vector<with_bool>{};
  x.resize(40U);
  auto buf = cista::serialize<mode::SERIALIZE_BIG_ENDIAN>(x);
  buf[sizeof(x) + 20U * sizeof(with_bool) + offsetof(with_bool, b_)] = 2U;
  CHECK_THROWS((cista::deserialize<cista::offset::vector<with_bool>,
                                   mode::SERIALIZE_BIG_ENDIAN>(buf)));
}
#endif

TEST_CASE("byte order: big endian means the highest byte first") {
  auto x = cista::offset::vector<inner>{};
  for (auto i = 0U; i != 9U; ++i) {
    x.push_back({0x0102U, 0x0304U, 0x05060708U});
  }
  auto const buf = cista::serialize<mode::SERIALIZE_BIG_ENDIAN>(x);
  REQUIRE(buf.size() == sizeof(x) + 9U * sizeof(inner));
  for (auto i = std::size_t{0U}; i != 9U * sizeof(inner); ++i) {
    CHECK(buf[sizeof(x) + i] == i % 8U + 1U);
  }
}

TEST_CASE("byte order: a function of the user for one byte order") {
  auto x = cista::offset::vector<own_function>{};
  for (auto i = 0U; i != 20U; ++i) {
    x.push_back({i, 100U + i});
  }
  auto const buf = cista::serialize<mode::SERIALIZE_BIG_ENDIAN>(x);
  for (auto i = 0U; i != 20U; ++i) {
    auto el = own_function{};
    std::memcpy(&el, buf.data() + sizeof(x) + i * sizeof(el), sizeof(el));
    CHECK(el.a_ == 100U + i);
    CHECK(el.b_ == i);
  }
}
