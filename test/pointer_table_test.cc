// If the target is a buffer, non-owning pointers are resolved after everything
// else has been saved. In a file, this is the case for the first ones. For
// other targets, it happens at once if possible. All have to find the same
// objects.

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <algorithm>
#include <memory>
#include <random>
#include <vector>

#include "doctest.h"

#ifdef SINGLE_HEADER
#include "cista.h"
#else
#include "cista/containers.h"
#include "cista/serialization.h"
#include "cista/targets/file.h"
#endif

using cista::mode;
using cista::offset_t;
using cista::pending_offset;
using cista::detail::pending_list;
using cista::detail::pointer_table;

namespace {

// A target that Cista does not know.
struct other_target : cista::buf<cista::byte_buf> {};

static_assert(cista::detail::is_buffer<cista::buf<cista::byte_buf>>::value);
static_assert(cista::detail::is_buffer<cista::buf<cista::buffer>>::value);
static_assert(!cista::detail::is_buffer<cista::file>::value);
static_assert(!cista::detail::is_buffer<other_target>::value);

struct in_offset {
  template <typename T>
  using vector = cista::offset::vector<T>;
  template <typename T>
  using indexed_vector = cista::offset::indexed_vector<T>;
  template <typename T>
  using unique_ptr = cista::offset::unique_ptr<T>;
  template <typename T>
  using ptr = cista::offset::ptr<T>;
};

struct in_raw {
  template <typename T>
  using vector = cista::raw::vector<T>;
  template <typename T>
  using indexed_vector = cista::raw::indexed_vector<T>;
  template <typename T>
  using unique_ptr = cista::raw::unique_ptr<T>;
  template <typename T>
  using ptr = cista::raw::ptr<T>;
};

struct item {
  std::uint64_t id_;
};

template <typename Containers>
struct items {
  template <typename T>
  using vector = typename Containers::template vector<T>;
  using unique_ptr = typename Containers::template unique_ptr<item>;
  using ptr = typename Containers::template ptr<item>;

  vector<ptr> first_;
  vector<unique_ptr> owned_;
  vector<ptr> second_;
  vector<unique_ptr> views_;  // each one is saved as an object of its own
  vector<ptr> third_;
  typename Containers::template indexed_vector<item> indexed_;
  vector<ptr> fourth_;
  vector<unique_ptr> more_views_;
  vector<ptr> fifth_;
};

// The content of a file after saving x to it. If it can also be read, pointers
// wait until the end. Otherwise it would be slow to change what has been
// written.
template <mode Mode, typename T>
cista::buffer saved_to_file(T const& x, char const* const open_mode) {
  constexpr auto const kName = "pointer_table_test.bin";
  {
    auto f = cista::file{kName, open_mode};
    cista::serialize<Mode>(f, x);
  }
  auto content = cista::file{kName, "r"}.content();
  std::remove(kName);
  return content;
}

template <typename A, typename B>
bool is_equal(A const& a, B const& b) {
  return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin());
}

template <mode Mode, typename T>
void check_same_bytes(T const& x) {
  constexpr auto const kMode = Mode | mode::ZERO_PADDING;
  auto at_the_end = cista::buf<cista::byte_buf>{};
  auto at_once = other_target{};
  cista::serialize<kMode>(at_the_end, x);
  cista::serialize<kMode>(at_once, x);
  CHECK(at_the_end.buf_ == at_once.buf_);
  CHECK(cista::serialize<kMode>(x) == at_once.buf_);
  CHECK(is_equal(saved_to_file<kMode>(x, "w+"), at_once.buf_));
#ifndef _WIN32  // where every file can be read
  if constexpr (!cista::is_mode_enabled(Mode, mode::WITH_INTEGRITY)) {
    CHECK(is_equal(saved_to_file<kMode>(x, "w"), at_once.buf_));
  }
#endif
}

// Pointers to all kinds of items, in every order.
template <typename Containers, mode Mode>
void check_random_items(bool const has_dangling_pointers) {
  using items_t = items<Containers>;
  using unique_ptr = typename items_t::unique_ptr;

  for (auto seed = 0U; seed != (has_dangling_pointers ? 3U : 150U); ++seed) {
    CAPTURE(seed);
    auto rng = std::mt19937{seed};
    auto const random = [&](std::size_t const n) {
      return static_cast<unsigned>(rng() % n);
    };

    auto const not_saved = std::make_unique<item>(item{99U});
    auto only_views = std::vector<item>(5U, item{50U});
    auto x = items_t{};
    auto candidates = std::vector<item*>{nullptr};
    for (auto i = 0U, n = random(40U); i != n; ++i) {
      x.owned_.emplace_back(unique_ptr{new item{i}, true});
      candidates.push_back(x.owned_.back().get());
    }
    // An empty indexed vector does not count: its pointers are still resolved
    // at the end.
    for (auto i = 0U, n = random(3U) * random(9U); i != n; ++i) {
      x.indexed_.emplace_back(item{1000U + i});
    }
    for (auto& i : x.indexed_) {
      candidates.push_back(&i);
    }
    for (auto* const views : {&x.views_, &x.more_views_}) {
      for (auto i = 0U, n = random(4U); i != n; ++i) {
        auto* const el = random(2U) == 0U
                             ? &only_views[random(only_views.size())]
                             : candidates[random(candidates.size())];
        if (el != nullptr) {
          views->emplace_back(unique_ptr{el, false});
          candidates.push_back(el);
        }
      }
    }
    if (has_dangling_pointers) {
      candidates.push_back(not_saved.get());
    }
    for (auto* const pointers :
         {&x.first_, &x.second_, &x.third_, &x.fourth_, &x.fifth_}) {
      for (auto i = 0U, n = random(20U); i != n; ++i) {
        pointers->emplace_back(candidates[random(candidates.size())]);
      }
    }

    check_same_bytes<Mode>(x);

    auto buf = cista::serialize<Mode>(x);
    auto const* const y = cista::deserialize<items_t, Mode>(buf);
    auto const check = [&](auto const& from, auto const& to) {
      REQUIRE(from.size() == to.size());
      for (auto i = 0U; i != from.size(); ++i) {
        item const* const a = cista::ptr_cast(from[i]);
        item const* const b = cista::ptr_cast(to[i]);
        if (a == nullptr || a == not_saved.get()) {
          CHECK(b == nullptr);
        } else {
          REQUIRE(b != nullptr);
          CHECK(b->id_ == a->id_);
        }
      }
    };
    check(x.first_, y->first_);
    check(x.second_, y->second_);
    check(x.third_, y->third_);
    check(x.fourth_, y->fourth_);
    check(x.fifth_, y->fifth_);
  }
}

template <typename Containers>
struct node {
  std::uint64_t id_;
  typename Containers::template ptr<node> a_, b_;
};

template <typename Containers>
using nodes = typename Containers::template vector<
    typename Containers::template unique_ptr<node<Containers>>>;

template <typename Containers>
nodes<Containers> make_nodes(unsigned const n) {
  auto x = nodes<Containers>{};
  for (auto i = 0U; i != n; ++i) {
    x.emplace_back(typename nodes<Containers>::value_type{
        new node<Containers>{i, nullptr, nullptr}, true});
  }
  for (auto i = 0U; i != n; ++i) {
    x[i]->a_ = x[(i * 7U + 3U) % n].get();
    x[i]->b_ = x[n - 1U - i].get();
  }
  return x;
}

// The first blocks of the lists have 32, 256, 2,048 and 16,384 elements.
template <typename Containers, mode Mode>
void check_many_nodes() {
  for (auto const n : {1U, 15U, 16U, 17U, 32U, 33U, 144U, 289U, 20'000U}) {
    CAPTURE(n);
    auto const x = make_nodes<Containers>(n);

    check_same_bytes<Mode>(x);

    auto buf = cista::serialize<Mode>(x);
    auto const& y = *cista::deserialize<nodes<Containers>, Mode>(buf);
    REQUIRE(y.size() == n);
    auto n_wrong = 0U;
    for (auto i = 0U; i != n; ++i) {
      n_wrong += y[i]->id_ != i || y[i]->a_ != y[(i * 7U + 3U) % n].get() ||
                         y[i]->b_ != y[n - 1U - i].get()
                     ? 1U
                     : 0U;
    }
    CHECK(n_wrong == 0U);
  }
}

}  // namespace

namespace own_functions {

// Saves its member twice. (So the place for an offset cannot hold the pointer
// until it is resolved.)
struct twice {
  cista::offset::ptr<item> ptr_;
};

template <typename Ctx>
void serialize(Ctx& c, twice const* const x, offset_t const pos) {
  cista::serialize(c, &x->ptr_, pos + cista_member_offset(twice, ptr_));
  cista::serialize(c, &x->ptr_, pos + cista_member_offset(twice, ptr_));
}

template <typename Ctx>
void deserialize(Ctx const& c, twice* const x) {
  cista::deserialize(c, &x->ptr_);
}

// Only refers to an object that has already been saved.
struct backward {
  cista::offset::ptr<item> ptr_;
};

template <typename Ctx>
void serialize(Ctx& c, backward const* const x, offset_t const pos) {
  auto const ptr_pos = pos + cista_member_offset(backward, ptr_);
  if (!c.resolve_pointer(x->ptr_, ptr_pos, false)) {
    c.write(ptr_pos, cista::convert_endian<Ctx::MODE>(cista::NULLPTR_OFFSET));
  }
}

template <typename Ctx>
void deserialize(Ctx const& c, backward* const x) {
  cista::deserialize(c, &x->ptr_);
}

// Recorded in the way of older versions of Cista, without add_object().
struct recorded {
  std::uint64_t id_;
};

template <typename Ctx>
void serialize(Ctx& c, recorded const* const x, offset_t const pos) {
  c.offsets_.emplace(x, pos);
  cista::serialize(c, &x->id_, pos + cista_member_offset(recorded, id_));
}

struct recorded_data {
  cista::offset::ptr<recorded> to_b_;
  recorded a_, b_;
  cista::offset::ptr<recorded> to_a_;
  cista::offset::unique_ptr<item> item_;
  cista::offset::ptr<item> to_item_;
};

struct data {
  cista::offset::vector<cista::offset::unique_ptr<item>> objects_;
  cista::offset::vector<twice> twice_;
  cista::offset::ptr<item> to_last_;
  cista::offset::vector<backward> backward_;
  cista::offset::ptr<item> to_first_;
  cista::offset::vector<cista::offset::unique_ptr<item>> more_objects_;
};

}  // namespace own_functions

TEST_CASE("pointer list: elements stay in order") {
  // The sizes at which a new block begins.
  for (auto const n : {0U, 1U, 31U, 32U, 33U, 287U, 288U, 289U, 2'336U, 2'337U,
                       18'720U, 18'721U, 149'792U, 149'793U, 300'000U}) {
    CAPTURE(n);
    auto list = std::make_unique<pending_list>();
    auto const ptr_of = [](std::size_t const i) {
      return reinterpret_cast<void const*>(i * 8U + 8U);
    };
    for (auto i = std::size_t{0U}; i != n; ++i) {
      list->emplace_back(ptr_of(i), static_cast<offset_t>(i));
    }
    CHECK(list->empty() == (n == 0U));
    CHECK(list->size() == n);

    auto next = std::size_t{0U};
    auto n_wrong = 0U;
    list->for_each(
        [&](pending_offset const& x) {
          n_wrong += x.origin_ptr_ != ptr_of(next) ||
                             x.pos_ != static_cast<offset_t>(next)
                         ? 1U
                         : 0U;
          ++next;
        },
        [&](pending_offset const& x) {
          n_wrong += x.pos_ != static_cast<offset_t>(next + 16U) ? 1U : 0U;
        });
    CHECK(next == n);
    CHECK(n_wrong == 0U);
  }
}

TEST_CASE("pointer table: finds every object") {
  // Distances of 1 and 8: several objects start their search at one slot. The
  // largest addresses still fit into 32 bits.
  for (auto const distance : {1U, 8U, 16U, 48U, 64U, 4096U, 1U << 18U}) {
    for (auto const n : {0U, 1U, 15U, 16U, 17U, 32U, 33U, 1'000U, 5'000U}) {
      CAPTURE(distance);
      CAPTURE(n);
      auto const ptr_of = [&](std::uintptr_t const i) {
        return reinterpret_cast<void const*>(0x1000'0000U + i * distance);
      };
      auto objects = pending_list{};
      for (auto i = 0U; i != n; ++i) {
        objects.emplace_back(ptr_of(i), static_cast<offset_t>(i));
      }
      for (auto i = 0U; i < n; i += 3U) {  // not the first ones
        objects.emplace_back(ptr_of(i), -1);
      }

      auto const table = pointer_table{objects};
      auto n_wrong = 0U;
      for (auto i = 0U; i != n; ++i) {
        auto const* const x = table.find(ptr_of(i));
        n_wrong += x == nullptr || x->origin_ptr_ != ptr_of(i) ||
                           x->pos_ != static_cast<offset_t>(i)
                       ? 1U
                       : 0U;
      }
      CHECK(n_wrong == 0U);
      CHECK(table.find(ptr_of(n)) == nullptr);
      CHECK(table.find(ptr_of(2U * n + 1U)) == nullptr);
    }
  }
}

TEST_CASE("pointers: resolved at the end and at once") {
  SUBCASE("offset") { check_random_items<in_offset, mode::NONE>(false); }
#ifndef CISTA_TEST_NO_RAW_SERIALIZATION
  SUBCASE("raw") { check_random_items<in_raw, mode::NONE>(false); }
#endif
  SUBCASE("big endian") {
    check_random_items<in_offset, mode::SERIALIZE_BIG_ENDIAN>(false);
  }
  SUBCASE("dangling") { check_random_items<in_offset, mode::NONE>(true); }
}

TEST_CASE("pointers: many objects") {
  SUBCASE("offset") { check_many_nodes<in_offset, mode::NONE>(); }
#ifndef CISTA_TEST_NO_RAW_SERIALIZATION
  SUBCASE("raw") { check_many_nodes<in_raw, mode::WITH_INTEGRITY>(); }
#endif
  SUBCASE("big endian") {
    check_many_nodes<in_offset, mode::SERIALIZE_BIG_ENDIAN>();
  }
}

// 8 MB, twice as much as the cache of a file has.
TEST_CASE("pointers: in a large file") {
  auto const x = make_nodes<in_offset>(250'000U);
  auto const buf = cista::serialize(x);
  CHECK(is_equal(saved_to_file<mode::NONE>(x, "w+"), buf));
#ifndef _WIN32
  CHECK(is_equal(saved_to_file<mode::NONE>(x, "w"), buf));
#endif
}

// They need memory. So only the first 2^20 wait in a file.
TEST_CASE("pointers: many in a file") {
  constexpr auto const kMax = std::size_t{1U} << 20U;

  struct many_pointers {
    cista::offset::unique_ptr<item> first_;
    cista::offset::vector<cista::offset::ptr<item>> ptrs_;
    cista::offset::unique_ptr<item> last_;
  };

  auto x = many_pointers{};
  x.first_ = cista::offset::make_unique<item>(item{1U});
  x.last_ = cista::offset::make_unique<item>(item{2U});
  for (auto const n : {kMax - 1U, kMax, kMax + 1U, kMax + 1'000U}) {
    CAPTURE(n);
    while (x.ptrs_.size() != n) {
      x.ptrs_.emplace_back(x.ptrs_.size() % 3U == 0U ? x.last_.get()
                                                     : x.first_.get());
    }
    CHECK(is_equal(saved_to_file<mode::NONE>(x, "w+"), cista::serialize(x)));
  }
}

TEST_CASE("pointers: how many wait in a file") {
  constexpr auto const kName = "pointer_table_test_wait.bin";

  auto const n_waiting = [&](char const* const open_mode, bool const is_cached,
                             std::size_t const n) {
    auto const x = item{1U};
    auto f = cista::file{kName, open_mode};
    if (is_cached) {
      f.start_caching();
    }
    auto result = std::size_t{0U};
    {
      auto c = cista::serialization_context<cista::file, mode::NONE>{f};
      c.add_object(&x, c.write(&x, sizeof(x)));
      auto const pos = c.write(&x, sizeof(x));
      for (auto i = std::size_t{0U}; i != n; ++i) {
        c.resolve_pointer(&x, pos);
      }
      result = c.pending_.size();
      c.resolve_pending_pointers();
    }
    f.flush();
    return result;
  };

#ifdef _WIN32
  CHECK(n_waiting("w+", true, 100U) == 0U);
#else
  constexpr auto const kMax = std::size_t{1U} << 20U;
  CHECK(n_waiting("w+", true, 100U) == 100U);
  CHECK(n_waiting("w+", true, kMax) == kMax);
  CHECK(n_waiting("w+", true, kMax + 100U) == kMax);
  CHECK(n_waiting("w", true, 100U) == 0U);
#endif
  CHECK(n_waiting("w+", false, 100U) == 0U);
  CHECK(std::remove(kName) == 0);
}

TEST_CASE("pointers: functions of the user") {
  using namespace own_functions;

  auto x = data{};
  for (auto i = 0U; i != 3U; ++i) {
    x.objects_.emplace_back(cista::offset::make_unique<item>(item{i}));
    x.more_objects_.emplace_back(
        cista::offset::make_unique<item>(item{10 + i}));
  }
  x.twice_.emplace_back(twice{x.objects_[1].get()});
  x.twice_.emplace_back(twice{x.more_objects_[1].get()});
  x.twice_.emplace_back(twice{nullptr});
  x.to_last_ = x.more_objects_[2].get();
  x.to_first_ = x.objects_[0].get();

  SUBCASE("a member is saved twice") {}
  SUBCASE("only pointers to saved objects") {
    // From here on, all objects are in offsets_.
    x.backward_.emplace_back(backward{x.objects_[2].get()});
    x.backward_.emplace_back(backward{x.more_objects_[0].get()});
    x.backward_.emplace_back(backward{nullptr});
  }

  check_same_bytes<mode::NONE>(x);

  auto buf = cista::serialize(x);
  auto const& y = *cista::deserialize<data>(buf);
  REQUIRE(y.twice_.size() == 3U);
  CHECK(y.twice_[0].ptr_ == y.objects_[1].get());
  CHECK(y.twice_[1].ptr_ == y.more_objects_[1].get());
  CHECK(y.twice_[2].ptr_ == nullptr);
  CHECK(y.to_last_ == y.more_objects_[2].get());
  CHECK(y.to_first_ == y.objects_[0].get());
  if (!x.backward_.empty()) {
    REQUIRE(y.backward_.size() == 3U);
    CHECK(y.backward_[0].ptr_ == y.objects_[2].get());
    CHECK(y.backward_[1].ptr_ == nullptr);
    CHECK(y.backward_[2].ptr_ == nullptr);
  }
}

TEST_CASE("pointers: objects in offsets_") {
  using namespace own_functions;

  auto x = recorded_data{};
  x.a_.id_ = 1U;
  x.b_.id_ = 2U;
  x.to_a_ = &x.a_;
  x.to_b_ = &x.b_;
  x.item_ = cista::offset::make_unique<item>(item{3U});
  x.to_item_ = x.item_.get();

  check_same_bytes<mode::NONE>(x);

  auto buf = cista::serialize(x);
  auto const& y = *cista::deserialize<recorded_data>(buf);
  CHECK(y.to_a_ == &y.a_);
  CHECK(y.to_b_ == &y.b_);
  CHECK(y.to_item_ == y.item_.get());
  CHECK(y.b_.id_ == 2U);
}
