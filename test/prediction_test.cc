// serialize() decides where the memory blocks are, so deserialize() can predict
// what every pointer has to be. If all of them are as predicted, it skips its
// usual checks. This must not accept anything that they would reject.

#include <cstdint>
#include <algorithm>
#include <exception>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "doctest.h"

#ifdef SINGLE_HEADER
#include "cista.h"
#else
#include "cista/attributes.h"
#include "cista/containers.h"
#include "cista/serialization.h"
#endif

#if CISTA_HAS_REFLECTION && !defined(CISTA_NO_PREDICTION)

using cista::mode;
namespace data = cista::offset;

namespace {

template <typename T, mode Mode = mode::NONE>
inline constexpr bool can_predict = cista::detail::can_predict_v<
    cista::deserialization_context<Mode>,
    cista::deep_check_context<Mode | mode::_PHASE_II>, T>;

template <typename T, mode Mode>
T* root_of(cista::byte_buf& b) {
  return reinterpret_cast<T*>(b.data() + cista::root_start<T>(Mode));
}

template <typename T, mode Mode = mode::NONE>
bool is_predicted(cista::byte_buf& b) {
  static_assert(can_predict<T, Mode>);
  return cista::detail::is_root_as_predicted<Mode>(
      b.data(), b.data() + b.size(), root_of<T, Mode>(b));
}

// The usual checks, without a prediction.
template <typename T, mode Mode = mode::NONE>
bool is_accepted(cista::byte_buf& b) {
  try {
    auto* const root = root_of<T, Mode>(b);
    auto const c =
        cista::deserialization_context<Mode>{b.data(), b.data() + b.size()};
    c.check_ptr(root);
    cista::detail::deserialize_all(c, root);
    return true;
  } catch (std::exception const&) {
    return false;
  }
}

struct leaf {
  bool operator==(leaf const&) const = default;
  std::uint64_t a_;
  std::uint32_t b_, c_;
};

struct node {
  std::uint8_t level_;
  bool flag_;
  data::ptr<node> parent_;
  data::string name_;
  data::vector<data::unique_ptr<node>> children_;
};

struct members {
  auto cista_members() { return std::tie(a_, b_, c_); }
  std::uint32_t a_;
  data::string b_;
  data::vector<leaf> c_;
};

struct ordered_numbers {
  bool cista_is_consistent() const {
    return std::is_sorted(begin(v_), end(v_));
  }
  data::vector<std::uint16_t> v_;
};

enum class[[= cista::attr::strict_enum]] color : std::uint8_t {
  RED,
  GREEN = 7
};

struct[[= cista::attr::reflect]] annotated {
  color color_{color::RED};
  [[= cista::attr::skip]] std::uint32_t cache_{0U};
  data::vector<color> colors_;
};

struct wide {
  data::string a_, b_, c_, d_, e_, f_, g_, h_, i_, j_, k_, l_, m_, n_, o_, p_;
  data::vector<std::uint16_t> q_, r_;
};

using id = cista::strong<std::uint32_t, struct id_tag>;

struct containers {
  data::vector<leaf> leaves_;
  data::vector<data::unique_ptr<leaf>> owned_;
  data::vector<data::string> strings_;
  data::vector<data::cstring> cstrings_;
  data::vector<data::vector<data::vector<std::uint8_t>>> nested_;
  data::indexed_vector<leaf> indexed_;
  data::ptr<leaf> into_indexed_;
  data::unique_ptr<node> tree_;
};

struct tables {
  data::hash_map<data::string, data::vector<std::uint32_t>> map_;
  data::hash_map<std::uint32_t, data::string> small_map_, empty_map_;
  data::hash_set<std::uint64_t> set_;
  data::string last_;
};

struct parts {
  data::vector<cista::optional<data::string>> optionals_;
  data::vector<cista::variant<std::uint8_t, data::string, leaf>> variants_;
  cista::tuple<bool, data::string, std::uint16_t> tuple_;
  cista::pair<data::string, bool> pair_;
  cista::array<data::string, 2U> array_;
  data::string c_array_[2U];
  data::vecvec<id, data::string> vecvec_;
  data::mutable_fws_multimap<id, std::uint16_t> multimap_;
  data::bitvec bitvec_;
  cista::bitset<70U> bitset_;
  data::vector_map<id, id> ids_;
};

struct user_types {
  members members_;
  ordered_numbers ordered_;
  annotated annotated_;
  wide wide_;
};

struct all {
  containers containers_;
  tables tables_;
  parts parts_;
  user_types user_types_;
};

data::string text(unsigned const n) {
  return data::string{std::string(n, 'x')};
}

void init(node& x, data::ptr<node> const parent, unsigned const level) {
  x.level_ = static_cast<std::uint8_t>(level);
  x.flag_ = level % 2U == 0U;
  x.parent_ = parent;
  x.name_ = text(level * 9U);
  if (level != 0U) {
    for (auto i = 0U; i != 2U; ++i) {
      x.children_.emplace_back(data::make_unique<node>());
      init(*x.children_.back(), &x, level - 1U);
    }
    x.children_.emplace_back();
  }
}

void init(containers& x) {
  for (auto i = 0U; i != 4U; ++i) {
    auto const l = leaf{i, i + 1U, i + 2U};
    x.leaves_.emplace_back(l);
    x.owned_.emplace_back(i % 3U == 1U ? data::unique_ptr<leaf>{}
                                       : data::make_unique<leaf>(l));
    x.strings_.emplace_back(text(i * 8U));
    x.cstrings_.emplace_back(std::string(i * 8U, 'x'));
    x.nested_.emplace_back().resize(i);
    x.indexed_.emplace_back(l);
  }
  x.nested_.back().back().emplace_back(std::uint8_t{1U});
  x.into_indexed_ = &x.indexed_[1U];
  x.tree_ = data::make_unique<node>();
  init(*x.tree_, nullptr, 2U);
}

void init(tables& x) {
  for (auto i = 0U; i != 16U; ++i) {
    x.map_[text(i * 2U)].resize(i % 3U, i);
    x.set_.emplace(i);
  }
  for (auto i = 0U; i != 4U; ++i) {
    x.small_map_.emplace(i, text(i * 8U));
  }
  x.last_ = text(20U);
}

void init(parts& x) {
  for (auto i = 0U; i != 4U; ++i) {
    x.optionals_.emplace_back();
    x.variants_.emplace_back(cista::variant<std::uint8_t, data::string, leaf>{
        static_cast<std::uint8_t>(i)});
    if (i % 2U != 0U) {
      x.optionals_.back() = text(i * 8U);
      x.variants_.back() = text(i * 9U);
    }
    x.vecvec_.emplace_back(std::vector<data::string>(i, text(i * 7U)));
    x.multimap_[id{i}].resize(i, 7U);
    x.ids_.emplace_back(id{i});
  }
  cista::get<1>(x.tuple_) = text(17U);
  x.pair_ = {text(19U), true};
  x.array_[1U] = text(21U);
  x.c_array_[0U] = text(23U);
  x.bitvec_.resize(100U);
  x.bitvec_.set(99U, true);
  x.bitset_.set(65U, true);
}

void init(user_types& x) {
  for (auto i = 0U; i != 4U; ++i) {
    x.members_.c_.emplace_back(leaf{i, i + 1U, i + 2U});
    x.ordered_.v_.emplace_back(static_cast<std::uint16_t>(i));
    x.annotated_.colors_.emplace_back(i % 2U == 0U ? color::RED : color::GREEN);
    x.wide_.r_.emplace_back(std::uint16_t{1U});
  }
  x.members_.b_ = text(25U);
  x.wide_.c_ = text(27U);
}

void init(all& x) {
  init(x.containers_);
  init(x.tables_);
  init(x.parts_);
  init(x.user_types_);
}

template <mode Mode = mode::NONE, typename T>
cista::byte_buf serialize(T const& x) {
  return cista::serialize<Mode | mode::ZERO_PADDING>(x);
}

// Changes every byte in several ways.
template <typename T, mode Mode = mode::NONE>
void check_changed_bytes() {
  auto value = T{};
  init(value);
  auto const valid = serialize<Mode>(value);
  auto n_predicted = 0U, n_accepted = 0U, n_rejected = 0U;
  auto b = valid;
  for (auto i = std::size_t{0U}; i != valid.size(); ++i) {
    auto const x = valid[i];
    for (auto const y : {x + 1, x - 8, x + 16, x ^ 0x80, 0, 0xFF}) {
      b[i] = static_cast<std::uint8_t>(y);
      auto predicted = false;
      try {
        predicted = is_predicted<T, Mode>(b);
      } catch (std::exception const&) {
      }
      auto const accepted = is_accepted<T, Mode>(b);
      if (predicted && !accepted) {
        FAIL_CHECK("wrong prediction: byte ", i, " is ", y);
      }
      n_predicted += predicted ? 1U : 0U;
      n_accepted += accepted ? 1U : 0U;
      n_rejected += accepted ? 0U : 1U;
    }
    b[i] = x;
  }
  CHECK(n_predicted != 0U);
  CHECK(n_accepted > n_predicted);
  CHECK(n_rejected != 0U);
}

struct raw_ptr {
  leaf* p_;
};
struct with_function {
  data::vector<std::uint32_t> v_;
};
template <typename Ctx>
void check_state(Ctx const&, with_function*) {}
struct deep_function {
  data::vector<std::uint32_t> v_;
};
template <mode Mode>
void check_state(cista::deep_check_context<Mode> const&, deep_function*) {}

static_assert(can_predict<all>);
static_assert(can_predict<all, mode::WITH_INTEGRITY | mode::_CONST>);

// Loading converts numbers or pointers.
static_assert(!can_predict<all, mode::SERIALIZE_BIG_ENDIAN>);
static_assert(!can_predict<raw_ptr>);
static_assert(!can_predict<cista::raw::vector<leaf>>);
static_assert(!can_predict<data::vector<cista::raw::string>>);

// A function of the user does the work.
static_assert(!can_predict<data::vector<with_function>>);
static_assert(can_predict<deep_function>);
static_assert(!can_predict<deep_function, mode::DEEP_CHECK>);

// DEEP_CHECK follows pointers, UNCHECKED checks nothing.
static_assert(!can_predict<all, mode::DEEP_CHECK>);
static_assert(can_predict<data::vector<data::string>, mode::DEEP_CHECK>);
static_assert(!can_predict<all, mode::UNCHECKED>);

}  // namespace

TEST_CASE("prediction: data from serialize") {
  auto x = all{};
  auto b = serialize(x);
  CHECK(is_predicted<all>(b));

  init(x);
  b = serialize(x);
  CHECK(is_predicted<all>(b));
  auto const copy = b;
  auto const& y = *cista::deserialize<all>(b);
  CHECK(b == copy);
  auto const& tree = *y.containers_.tree_;
  CHECK(tree.children_[1U]->children_[0U]->parent_ == tree.children_[1U].get());
  CHECK(y.containers_.into_indexed_ == &y.containers_.indexed_[1U]);
  CHECK(y.tables_.map_.at(text(26U)) == data::vector<std::uint32_t>{13U});
  CHECK(y.user_types_.wide_.r_.size() == 4U);

  constexpr auto const kMode = mode::WITH_INTEGRITY | mode::WITH_STATIC_VERSION;
  b = serialize<kMode>(x);
  CHECK(is_predicted<all, kMode | mode::_CONST>(b));
}

TEST_CASE("prediction: changed bytes") {
  check_changed_bytes<containers>();
  check_changed_bytes<tables, mode::DEEP_CHECK>();
  check_changed_bytes<parts>();
  check_changed_bytes<user_types, mode::WITH_STATIC_VERSION>();
}

TEST_CASE("prediction: the last block") {
  // Longer than the buffer: both sizes of the vector have to match.
  using vector = data::vector<leaf>;
  auto v = vector{};
  v.emplace_back(leaf{1U, 2U, 3U});
  auto b = serialize(v);
  CHECK(is_predicted<vector>(b));
  for (auto const n : {2U, 0x10000000U, 0x20000000U, 0xFFFFFFFFU}) {
    root_of<vector, mode::NONE>(b)->used_size_ = n;
    root_of<vector, mode::NONE>(b)->allocated_size_ = n;
    CHECK(!is_predicted<vector>(b));
    CHECK_THROWS(cista::deserialize<vector>(b));
  }

  // The same with 64 bits, where the size in bytes can overflow.
  using large_vector =
      cista::basic_vector<leaf, data::ptr, false, std::uint64_t>;
  auto w = large_vector{};
  w.emplace_back(leaf{1U, 2U, 3U});
  b = serialize(w);
  CHECK(is_predicted<large_vector>(b));
  for (auto const n : {std::uint64_t{2U}, (std::uint64_t{1U} << 60U) + 1U,
                       ~std::uint64_t{0U}}) {
    root_of<large_vector, mode::NONE>(b)->used_size_ = n;
    root_of<large_vector, mode::NONE>(b)->allocated_size_ = n;
    CHECK(!is_predicted<large_vector>(b));
    CHECK_THROWS(cista::deserialize<large_vector>(b));
  }
}

TEST_CASE("prediction: valid data in another order") {
  using strings = data::vector<data::string>;
  auto x = strings{};
  x.emplace_back("the first string");
  x.emplace_back("the other string");
  auto b = serialize(x);
  auto& y = *root_of<strings, mode::NONE>(b);
  std::swap(y[0U], y[1U]);
  CHECK(!is_predicted<strings>(b));
  CHECK((*cista::deserialize<strings>(b))[0U] == "the other string");
}

TEST_CASE("prediction: valid plain data behind a gap") {
  using vector = data::vector<cista::indexed<leaf>>;
  auto x = vector{};
  x.resize(2U);
  x[1U].b_ = 7U;
  auto b = serialize(x);
  CHECK(is_predicted<vector>(b));

  b.insert(begin(b) + sizeof(vector), alignof(leaf), std::uint8_t{0U});
  root_of<vector, mode::NONE>(b)->el_.offset_ += alignof(leaf);
  CHECK(!is_predicted<vector>(b));
  auto const* const y = cista::deserialize<vector>(b);
  CHECK(y == root_of<vector, mode::NONE>(b));
  CHECK(y->size() == 2U);
  CHECK((*y)[1U].b_ == 7U);

  b.pop_back();
  CHECK_THROWS(cista::deserialize<vector>(b));
}

struct refers_to_flag {
  auto cista_members() { return std::tie(*ptr_); }
  data::ptr<bool> ptr_;
};

TEST_CASE("prediction: members that are not in the object") {
  auto b = cista::byte_buf(sizeof(refers_to_flag) + 1U);
  auto& x = *root_of<refers_to_flag, mode::NONE>(b);
  auto const* const flag =
      reinterpret_cast<bool const*>(b.data() + sizeof(refers_to_flag));
  x.ptr_ = flag;
  CHECK(is_predicted<refers_to_flag>(b));
  CHECK_NOTHROW(cista::deserialize<refers_to_flag>(b));

  x.ptr_ = flag + (1U << 30U);
  CHECK(!is_predicted<refers_to_flag>(b));
  CHECK_THROWS(cista::deserialize<refers_to_flag>(b));
}

TEST_CASE("prediction: deeply nested data") {
  auto x = node{};
  auto* last = &x;
  auto const add = [&] {
    last->children_.emplace_back(data::make_unique<node>());
    last = last->children_[0U].get();
  };
  for (auto i = 0U; i != 15U; ++i) {
    add();  // a vector and a unique_ptr
  }
  auto b = serialize(x);
  CHECK(is_predicted<node>(b));
  add();
  b = serialize(x);
  CHECK(!is_predicted<node>(b));
  CHECK_NOTHROW(cista::deserialize<node>(b));
}

TEST_CASE("prediction: a buffer that is not aligned") {
  auto const v = data::vector<std::uint64_t>{1U, 2U, 3U};
  auto const b = serialize(v);
  auto moved = cista::byte_buf(b.size() + 4U);
  std::copy(begin(b), end(b), begin(moved) + 4);
  CHECK_THROWS(cista::deserialize<data::vector<std::uint64_t>>(
      moved.data() + 4, moved.data() + moved.size()));
}

#endif
