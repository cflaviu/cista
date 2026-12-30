#include "doctest.h"

#include <cstdint>
#include <map>
#include <tuple>
#include <utility>

#ifdef SINGLE_HEADER
#include "cista.h"
#else
#include "cista/containers.h"
#include "cista/serialization.h"
#include "cista/type_hash/static_type_hash.h"
#include "cista/type_hash/type_hash.h"
#endif

namespace hash_test {
struct s1 {
  int i;
  struct {
    int j;
  } k;
};

struct s2 {
  struct {
    int i;
  } j;
  int k;
};
}  // namespace hash_test

namespace data = cista::offset;

namespace rec_hash_test {

struct B;
struct C;

struct A {
  data::unique_ptr<B> m1_;
  B const* m2_;
};

struct B {
  B const* m1_;
  A const* m2_;
  C const* m3_;
};

struct C {
  A const* m1_;
};

};  // namespace rec_hash_test

TEST_CASE("hash int struct != int") {
  CHECK(cista::type_hash<hash_test::s1>() != cista::type_hash<hash_test::s2>());
}

TEST_CASE("hash test struct field order") {
  auto const is32 = sizeof(cista::offset_t) == 4U;
#if defined(CISTA_FNV1A)
  CHECK((is32 ? 17656074068566830560ULL : 2060989771674233508ULL) ==
        cista::type_hash<hash_test::s1>());
  CHECK((is32 ? 9596506313732747147ULL : 8501584041991634637ULL) ==
        cista::type_hash<hash_test::s2>());
#else
  CHECK((is32 ? 2696068561548734112ULL : 8536315465132242898ULL) ==
        cista::type_hash<hash_test::s1>());
  CHECK((is32 ? 2497505724321670469ULL : 8775623280686082989ULL) ==
        cista::type_hash<hash_test::s2>());
#endif
}

TEST_CASE("recursive type hash does work") {
#if defined(CISTA_FNV1A)
  CHECK((sizeof(cista::offset_t) == 4U
             ? 14245511089706209772ULL
             : 6208585983120472160ULL) == cista::type_hash<rec_hash_test::A>());
#else
  CHECK((sizeof(cista::offset_t) == 4U ? 12109385849585862041ULL
                                       : 16672469778545700960ULL) ==
        cista::type_hash<rec_hash_test::A>());
#endif
}

namespace pinned {

// Compilers write the name of tag<int const*> differently.
template <typename T>
struct tag {};

struct leaf {
  std::int16_t a_;
  double b_;
};

struct with_arrays {
  auto cista_members() { return std::tie(a_, b_, c_); }
  std::int32_t a_[3];
  double b_[2];
  std::int32_t c_[1];
};

struct one_element_arrays {
  leaf a_[1];
  data::string b_[1];
};

// One member for (almost) every type that has a rule of its own.
struct everything {
  bool a_;
  std::uint64_t b_;
  double c_;
  void* d_;
  everything const* e_;
  leaf f_;
  leaf const* g_;
  data::ptr<everything> h_;
  data::unique_ptr<leaf> i_;
  data::vector<data::unique_ptr<everything>> j_;
  data::string k_;
  data::string_view l_;
  data::hash_map<std::uint32_t, data::string> m_;
  data::hash_set<std::uint32_t> n_;
  cista::pair<std::uint8_t, leaf> o_;
  cista::tuple<std::int8_t, leaf, double> p_;
  cista::variant<std::int8_t, data::string> q_;
  cista::optional<leaf> r_;
  cista::array<leaf, 3> s_;
  cista::strong<std::uint32_t, tag<int const*>> t_;
  cista::bitset<100> u_;
  with_arrays v_;
  one_element_arrays w_;
};

// Types with a type_hash function of the user. The function sees the members of
// a default constructed instance and the types visited so far.
struct by_reference {
  std::int32_t a_{7};
};

struct by_value {
  std::int32_t a_;
};

inline cista::hash_t type_hash(by_reference const& el, cista::hash_t const h,
                               std::map<cista::hash_t, unsigned>&) noexcept {
  return cista::hash_combine(h, el.a_);
}

inline cista::hash_t type_hash(by_value, cista::hash_t const h,
                               std::map<cista::hash_t, unsigned>& done) {
  return cista::type_hash(leaf{}, cista::hash_combine(h, done.size()), done);
}

struct customized {
  leaf a_;
  by_reference b_;
  data::vector<by_value> c_;
  by_reference d_[1];
  data::ptr<customized> e_;
  cista::optional<by_reference> f_;
  data::ptr<std::int32_t[3]> g_;
  std::int8_t h_[1][1];
  double i_;
};

}  // namespace pinned

// mode::WITH_VERSION and mode::WITH_STATIC_VERSION write these values: they are
// those of the C++17 implementation before the C++26 backends (for WYHASH: of
// 0da1e72) and must not change. The static hashes are from 27011e4, which has
// added the size of C arrays.
TEST_CASE("type hashes are those of the last release") {
  struct hashes {
    cista::hash_t type_hash_, static_type_hash_;
  };
#if defined(CISTA_XXH3)
  constexpr auto const with_arrays =
      hashes{0xe965c85665b5e8c8ULL, 0xb6ea8655639829ceULL};
  constexpr auto const one_element_arrays =
      hashes{0x20365e65e18a0c9eULL, 0x3dc4157f24431d82ULL};
  constexpr auto const everything =
      hashes{0xba4e690105ec1893ULL, 0x983056871d57e436ULL};
  constexpr auto const customized = 0x31e554dbffcde7b9ULL;
#elif defined(CISTA_FNV1A)
  constexpr auto const with_arrays =
      hashes{0xed6f51897138a7b1ULL, 0x000d6782f9f20062ULL};
  constexpr auto const one_element_arrays =
      hashes{0x58fc669e1a023b53ULL, 0x847cc48eb22f7f6dULL};
  constexpr auto const everything =
      hashes{0x8385c076a7f57f06ULL, 0x12396500e2e05b4cULL};
  constexpr auto const customized = 0xf04198c9a88802beULL;
#else
  constexpr auto const with_arrays =
      hashes{0x801b6ddcd737bb5fULL, 0x04d6bb5d8b4cb591ULL};
  constexpr auto const one_element_arrays =
      hashes{0x883c414a3458c8d0ULL, 0xc81f80f602723367ULL};
  constexpr auto const everything =
      hashes{0x176f618b312d4fd3ULL, 0x662700df4ff1cbaeULL};
  constexpr auto const customized = 0xda38f98eb061a38fULL;
#endif

  if constexpr (sizeof(cista::offset_t) == 8U && sizeof(void*) == 8U) {
    using cista::static_type_hash;
    using cista::type_hash;
    CHECK(type_hash<pinned::with_arrays>() == with_arrays.type_hash_);
    CHECK(static_type_hash<pinned::with_arrays>() ==
          with_arrays.static_type_hash_);
    CHECK(type_hash<pinned::one_element_arrays>() ==
          one_element_arrays.type_hash_);
    CHECK(static_type_hash<pinned::one_element_arrays>() ==
          one_element_arrays.static_type_hash_);
    CHECK(type_hash<pinned::everything>() == everything.type_hash_);
    CHECK(static_type_hash<pinned::everything>() ==
          everything.static_type_hash_);
    CHECK(type_hash<pinned::customized>() == customized);
  }
}

namespace large {

// Every type points to the next one.
template <int Length>
struct chain {
  data::ptr<chain<Length - 1>> next_;
};

template <>
struct chain<0> {
  std::int32_t end_;
};

struct array {
  auto cista_members() { return std::tie(values_); }
  std::int16_t values_[70000];
};

}  // namespace large

// The hash of a type graph that is too large for constant evaluation is
// computed at run time. It is the same.
TEST_CASE("type hash of large type graphs") {
  using cista::hash;
  using cista::hash_combine;
  using cista::detail::combine_offset_size;

  auto const chain_hash = [](int const length) {
    auto h = cista::hash_t{cista::BASE_HASH};
    for (auto i = 0; i != length; ++i) {
      h = hash_combine(h, hash("struct"), hash("pointer"));
    }
    return combine_offset_size(
        hash_combine(h, hash("struct"), hash("i"), sizeof(std::int32_t)));
  };
  CHECK(cista::type_hash<large::chain<100>>() == chain_hash(100));
  CHECK(cista::type_hash<large::chain<160>>() == chain_hash(160));

  // The first element, then references to it: the third type that is visited.
  auto h = hash_combine(cista::BASE_HASH, hash("struct"), hash("struct"),
                        hash("i"), sizeof(std::int16_t));
  for (auto i = 1; i != 70000; ++i) {
    h = hash_combine(h, 2U);
  }
  CHECK(cista::type_hash<large::array>() == combine_offset_size(h));

#if CISTA_HAS_CT_TYPE_HASH
  CHECK(cista::has_ct_type_hash_v<large::chain<100>>);
  CHECK(!cista::has_ct_type_hash_v<large::chain<160>>);
  CHECK(!cista::has_ct_type_hash_v<large::array>);
#endif
}

// (It is not known if MSVC keeps a name of this length.)
#if !defined(_MSC_VER)
TEST_CASE("type hash of a type with a very long name") {
  using long_name = std::make_index_sequence<5000U>;
  CHECK(cista::type_str<long_name>().size() > 20000U);
  CHECK(cista::type2str_hash<long_name>() ==
        cista::hash_combine(cista::hash(cista::canonical_type_str<long_name>()),
                            sizeof(long_name)));
}
#endif

namespace {

struct one_member {
  std::int32_t x_;
};

struct no_default_constructor {
  explicit no_default_constructor(std::int32_t const x) : x_{x} {}
  auto cista_members() { return std::tie(x_); }
  std::int32_t x_;
};

}  // namespace

TEST_CASE("type hash of a type without default constructor") {
  CHECK(cista::type_hash<no_default_constructor>() ==
        cista::type_hash<one_member>());
}

TEST_CASE("type hash of void pointers") {
  CHECK(cista::type_hash<void const*>() == cista::type_hash<void*>());
}

namespace with_setting {
static unsigned format = 1U;

struct user {
  int i_;
};
struct holder {
  data::vector<user> v_;
};

cista::hash_t type_hash(user const&, cista::hash_t const h,
                        std::map<cista::hash_t, unsigned>&) noexcept {
  return cista::hash_combine(h, format);
}
}  // namespace with_setting

TEST_CASE("type_hash<T>() calls the function of the user every time") {
  using with_setting::format;
  auto const a = cista::type_hash<with_setting::user>();
  auto const b = cista::type_hash<with_setting::holder>();
  format = 2U;
  CHECK(cista::type_hash<with_setting::user>() != a);
  CHECK(cista::type_hash<with_setting::holder>() != b);
  format = 1U;
  CHECK(cista::type_hash<with_setting::user>() == a);
  CHECK(cista::type_hash<with_setting::holder>() == b);
}

// The key type of a vector_map is also the type of its size. So maps with keys
// of 1, 4 and 8 bytes have a different layout and need different hashes.
TEST_CASE("static type hash of a vector depends on its size type") {
  using map8 = data::vector_map<std::uint8_t, int>;
  using map32 = data::vector_map<std::uint32_t, int>;
  using map64 = data::vector_map<std::uint64_t, int>;

  CHECK(cista::static_type_hash<map8>() != cista::static_type_hash<map32>());
  CHECK(cista::static_type_hash<map8>() != cista::static_type_hash<map64>());
  CHECK(cista::static_type_hash<map32>() != cista::static_type_hash<map64>());

  // A strong key has the layout of its base type, and a vector has 4 byte
  // sizes.
  using strong_key = cista::strong<std::uint32_t, struct strong_key_>;
  CHECK(cista::static_type_hash<data::vector_map<strong_key, int>>() ==
        cista::static_type_hash<map32>());
  CHECK(cista::static_type_hash<data::vector<int>>() ==
        cista::static_type_hash<map32>());

  // 300 entries saved with 4 byte sizes can't be loaded with 1 byte sizes (the
  // size would be 300 % 256 = 44).
  constexpr auto const kMode = cista::mode::WITH_STATIC_VERSION;
  auto m = map32{};
  m.resize(300U);
  auto buf = cista::serialize<kMode>(m);
  CHECK_THROWS((cista::deserialize<map8, kMode>(buf)));
  CHECK(cista::deserialize<map32, kMode>(buf)->size() == 300U);
}
