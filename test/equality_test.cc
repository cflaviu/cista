// cista::equal_to and the operators of strings compare values. Comparing the
// memory instead is faster, but not always the same.

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

#include "doctest.h"

#if defined(__clang__)
// The values of a float are compared on purpose.
#pragma clang diagnostic ignored "-Wfloat-equal"
#endif

#ifdef SINGLE_HEADER
#include "cista.h"
#else
#include "cista/containers.h"
#include "cista/equal_to.h"
#include "cista/hashing.h"
#endif

namespace data = cista::offset;

namespace equality_test {

template <typename T>
bool equal(T const& a, T const& b) {
  return cista::equal_to<T>{}(a, b);
}

// Short ones, long ones, and both sides of every limit: 8 characters, and 15 in
// a short string. Each of them with one other character at several places.
template <typename Char>
std::vector<std::basic_string<Char>> make_texts() {
  auto texts = std::vector<std::basic_string<Char>>{};
  for (auto const size :
       {0U, 1U, 2U, 3U, 6U, 7U, 8U, 9U, 14U, 15U, 16U, 17U, 31U, 32U, 40U}) {
    auto const text = std::basic_string<Char>(size, Char{'m'});
    texts.push_back(text);
    for (auto const pos : {0U, size / 2U, size - 1U}) {
      if (pos < size) {
        for (auto const c : {0x01, 0x6C, 0x7F, 0x80, 0xFF}) {
          texts.push_back(text);
          texts.back()[pos] = static_cast<Char>(c);
        }
      }
    }
  }
  return texts;
}

template <typename String>
void check_strings() {
  using char_t = typename String::CharT;
  using view_t = std::basic_string_view<char_t>;

  auto const texts = make_texts<char_t>();
  for (auto const& x : texts) {
    auto const a = String{view_t{x}};
    REQUIRE(a.size() == x.size());
    REQUIRE(a.view() == x);
    auto const a_view = view_t{x};
    for (auto const& y : texts) {
      auto const b = String{view_t{y}};
      auto const b_view = view_t{y};
      auto const not_owning = String{b_view, typename String::non_owning_t{}};

      auto const is_equal = x == y;
      auto const ok =  //
          (a == b) == is_equal && (a != b) == !is_equal &&
          (a == not_owning) == is_equal && (not_owning == a) == is_equal &&
          (a == b_view) == is_equal && (a_view == b) == is_equal &&
          (a < b) == (a_view < b_view) && (a > b) == (a_view > b_view) &&
          (a <= b) == (a_view <= b_view) && (a >= b) == (a_view >= b_view) &&
          equal(a, b) == is_equal &&
          cista::equal_to<String>{}(a, b_view) == is_equal &&
          cista::equal_to<String>{}(a, y) == is_equal &&
          cista::equal_to<view_t>{}(a_view, b) == is_equal;
      if (!ok) {
        CAPTURE(x.size());
        CAPTURE(y.size());
        CHECK(ok);
      }
    }
  }
}

// What is behind the end of a short string is not a part of it.
template <typename String>
void check_bytes_behind_the_end() {
  using char_t = typename String::CharT;
  auto const limit = static_cast<std::size_t>(String::short_length_limit);
  for (auto size = std::size_t{0U}; size != limit; ++size) {
    CAPTURE(size);
    auto const text = std::basic_string<char_t>(size, char_t{'a'});
    auto const expected = String{std::basic_string_view<char_t>{text}};
    auto a = String{std::basic_string_view<char_t>{
        text + std::basic_string<char_t>(limit - size, char_t{'b'})}};
    auto b = String{std::basic_string_view<char_t>{
        text + std::basic_string<char_t>(limit - size, char_t{'c'})}};
    REQUIRE(a != b);
    a[size] = char_t{0};
    b[size] = char_t{0};
    CHECK(a.size() == size);
    CHECK(a == b);
    CHECK(a == expected);
    CHECK(equal(a, b));
    CHECK(equal(a, expected));
    if constexpr (sizeof(char_t) == 1U) {
      CHECK(cista::hashing<String>{}(a) == cista::hashing<String>{}(expected));
    }
  }
}

struct with_float {
  std::uint32_t id_;
  float value_;
};

struct with_padding {
  std::uint8_t a_;
  std::uint32_t b_;
};

// Equal if the last digit is equal. An aggregate: equal_to compares the members
// and ignores the operator.
struct with_operator {
  friend bool operator==(with_operator const& a, with_operator const& b) {
    return a.x_ % 10U == b.x_ % 10U;
  }
  std::uint32_t x_, y_;
};

// With a hash function of its own, the operator decides.
struct with_hash {
  cista::hash_t hash(cista::hash_t const seed) const {
    return cista::hash_combine(seed, x_ % 10U);
  }
  friend bool operator==(with_hash const& a, with_hash const& b) {
    return a.x_ % 10U == b.x_ % 10U;
  }
  std::uint32_t x_, y_;
};

// The same for an enum, also as a member.
enum class digit : std::uint32_t {};
bool operator==(digit const a, digit const b) {
  return static_cast<std::uint32_t>(a) % 10U ==
         static_cast<std::uint32_t>(b) % 10U;
}
struct with_enum {
  digit x_;
  std::uint32_t y_;
};

struct plain {
  std::uint32_t a_, b_;
  std::uint64_t c_;
};

struct with_pointer {
  std::uint64_t id_;
  data::ptr<std::uint32_t> ptr_;
};

template <typename T>
data::vector<T> twice(T const& x) {
  auto v = data::vector<T>{};
  v.push_back(x);
  v.push_back(x);
  return v;
}

}  // namespace equality_test

using namespace equality_test;

TEST_CASE("strings: all comparisons are the same as for std::string_view") {
  check_strings<data::string>();
  check_strings<cista::raw::string>();
  check_strings<data::u16string>();
  check_strings<data::u32string>();
}

TEST_CASE("strings: bytes behind the end do not matter") {
  check_bytes_behind_the_end<data::string>();
  check_bytes_behind_the_end<cista::raw::string>();
  check_bytes_behind_the_end<data::u16string>();
  check_bytes_behind_the_end<data::u32string>();
}

// Functions like memcmp must not be called with them, even for 0 bytes.
TEST_CASE("equal_to: strings without memory") {
  auto const view = std::string_view{};
  REQUIRE(view.data() == nullptr);
  CHECK(equal(view, view));
  CHECK(cista::equal_to<data::string>{}(data::string{}, view));
  CHECK(cista::equal_to<std::string_view>{}(view, data::string{}));
  CHECK(!cista::equal_to<std::string_view>{}(view, data::string{"a"}));
  CHECK(equal(data::vector<plain>{}, data::vector<plain>{}));
}

TEST_CASE("equal_to: floating point numbers are not compared as bytes") {
  constexpr auto const nan = std::numeric_limits<float>::quiet_NaN();
  auto const zero = with_float{1U, 0.0F};
  auto const negative_zero = with_float{1U, -0.0F};
  auto const not_a_number = with_float{1U, nan};

  CHECK(equal(zero, negative_zero));
  CHECK(equal(twice(zero), twice(negative_zero)));
  CHECK(equal(twice(0.0), twice(-0.0)));
  CHECK(!equal(not_a_number, not_a_number));
  CHECK(!equal(twice(not_a_number), twice(not_a_number)));
  CHECK(!equal(twice(nan), twice(nan)));
}

TEST_CASE("equal_to: padding is not compared") {
  auto a = data::vector<with_padding>{};
  auto b = data::vector<with_padding>{};
  a.resize(20U);
  b.resize(20U);
  std::memset(static_cast<void*>(a.data()), 0xAA,
              a.size() * sizeof(with_padding));
  std::memset(static_cast<void*>(b.data()), 0x55,
              b.size() * sizeof(with_padding));
  for (auto i = 0U; i != a.size(); ++i) {
    a[i].a_ = b[i].a_ = static_cast<std::uint8_t>(i);
    a[i].b_ = b[i].b_ = i;
  }
  CHECK(equal(a[3U], b[3U]));
  CHECK(equal(a, b));
  b.back().b_ = 0U;
  CHECK(!equal(a, b));
}

TEST_CASE("equal_to: when the operator of the user decides") {
  CHECK(!equal(with_operator{1U, 2U}, with_operator{11U, 2U}));
  CHECK(!equal(twice(with_operator{1U, 2U}), twice(with_operator{11U, 2U})));
  CHECK(equal(twice(with_operator{1U, 2U}), twice(with_operator{1U, 2U})));

  CHECK(equal(with_hash{1U, 2U}, with_hash{11U, 3U}));
  CHECK(equal(twice(with_hash{1U, 2U}), twice(with_hash{11U, 3U})));
  CHECK(!equal(twice(with_hash{1U, 2U}), twice(with_hash{2U, 2U})));

  CHECK(equal(twice(digit{1U}), twice(digit{11U})));
  CHECK(
      equal(twice(with_enum{digit{1U}, 2U}), twice(with_enum{digit{11U}, 2U})));
  CHECK(
      !equal(twice(with_enum{digit{1U}, 2U}), twice(with_enum{digit{2U}, 2U})));
}

TEST_CASE("equal_to: every element and every member of a vector counts") {
  auto a = data::vector<plain>{};
  for (auto i = 0U; i != 40U; ++i) {
    a.push_back(plain{i, i + 1U, i * 7ULL});
  }
  auto const b = a;
  REQUIRE(equal(a, b));
  for (auto i = 0U; i != a.size(); ++i) {
    CAPTURE(i);
    auto x = a;
    x[i].a_ ^= 0x80000000U;
    CHECK(!equal(x, b));
    x = a;
    x[i].c_ ^= 1ULL << 63U;
    CHECK(!equal(x, b));
  }
  a.resize(39U);
  CHECK(!equal(a, b));
  CHECK(!equal(b, a));

  // Another container with the same elements.
  auto const ints = data::vector<std::uint32_t>{{1U, 2U, 3U}};
  auto const std_ints = std::vector<std::uint32_t>{1U, 2U, 3U};
  CHECK(cista::equal_to<data::vector<std::uint32_t>>{}(ints, std_ints));
  auto const wide_ints = std::vector<std::uint64_t>{1U, 2U, 3U};
  CHECK(cista::equal_to<data::vector<std::uint32_t>>{}(ints, wide_ints));
}

// An offset pointer is the distance to its target. Two of them with the same
// target have different bytes.
TEST_CASE("equal_to: offset pointers with the same target") {
  auto targets = data::array<std::uint32_t, 2U>{};
  auto const a = twice(with_pointer{1U, &targets[0U]});
  auto const b = twice(with_pointer{1U, &targets[0U]});
  auto const c = twice(with_pointer{1U, &targets[1U]});
  CHECK(equal(a, b));
  CHECK(!equal(a, c));
}
