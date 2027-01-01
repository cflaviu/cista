// DEEP_CHECK follows the pointers that do not own their target, and checks each
// target once. Once means: once for every type, because one address can be the
// target of pointers to several types.

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <memory>
#include <vector>

#include "doctest.h"

#ifdef SINGLE_HEADER
#include "cista.h"
#else
#include "cista/containers.h"
#include "cista/serialization.h"
#endif

namespace data = cista::offset;
using cista::mode;

namespace deep_check_test {

// Only valid if the byte is 0 or 1. The alignment is 1: every address in the
// buffer can be a target.
struct flag {
  bool value_;
};

struct flags {
  data::array<std::uint8_t, 200U> bytes_{};
  data::vector<data::ptr<flag>> pointers_;
  data::vector<std::uint8_t> last_;  // the end of the buffer
};

struct numbers {
  std::uint64_t a_{0U}, b_{0U};
};
struct name {
  data::string value_;
};
static_assert(sizeof(numbers) == sizeof(name));

struct two_types {
  numbers target_;
  data::ptr<numbers> first_;
  data::ptr<name> second_;
  data::ptr<numbers> third_;
};

struct many_targets {
  data::vector<numbers> targets_;
  data::vector<data::ptr<numbers>> as_numbers_;
  data::vector<data::ptr<name>> as_names_;
};

struct node {
  std::uint32_t id_{0U};
  data::ptr<node> next_;
  data::ptr<flag> flag_;
};
struct ring {
  data::array<node, 3U> nodes_;
  flag flag_{true};
};

template <typename T>
T* root(cista::byte_buf& buf) {
  return reinterpret_cast<T*>(buf.data());
}

// Serialize does not write pointers to something that is not saved as an object
// of this type. So the tests write them.
template <mode Mode, typename T>
void point_to(data::ptr<T>& p, void const* const target) {
  p.offset_ = cista::convert_endian<Mode>(cista::offset_between(&p, target));
}

template <typename T, mode Mode>
bool is_accepted(cista::byte_buf buf) {
  try {
    cista::deserialize<T, Mode>(buf);
    return true;
  } catch (std::exception const&) {
    return false;
  }
}

template <mode Mode>
void check_every_target() {
  auto x = flags{};
  x.pointers_.resize(x.bytes_.size());
  auto buf = cista::serialize<Mode>(x);
  for (auto i = 0U; i != x.bytes_.size(); ++i) {
    // The vector is still converted in the buffer: count from its elements.
    auto const block = buf.size() - x.bytes_.size() * sizeof(data::ptr<flag>);
    auto* const pointers =
        reinterpret_cast<data::ptr<flag>*>(buf.data() + block);
    point_to<Mode>(pointers[i], &root<flags>(buf)->bytes_[i]);
  }
  CHECK(is_accepted<flags, Mode>(buf));
  CHECK(is_accepted<flags, Mode | mode::DEEP_CHECK>(buf));

  for (auto i = 0U; i != x.bytes_.size(); ++i) {
    CAPTURE(i);
    auto invalid = buf;
    root<flags>(invalid)->bytes_[i] = 2U;
    CHECK(is_accepted<flags, Mode>(invalid));
    CHECK(!is_accepted<flags, Mode | mode::DEEP_CHECK>(invalid));
  }
}

}  // namespace deep_check_test

using namespace deep_check_test;

TEST_CASE("DEEP_CHECK: targets next to each other are all checked") {
  check_every_target<mode::NONE>();
  check_every_target<mode::SERIALIZE_BIG_ENDIAN>();
}

TEST_CASE("DEEP_CHECK: the last byte of a buffer is a target") {
  for (auto n = 1U; n != 70U; ++n) {
    CAPTURE(n);
    auto x = flags{};
    x.pointers_.resize(1U);
    x.last_.resize(n);
    auto buf = cista::serialize(x);
    auto* const pointer = reinterpret_cast<data::ptr<flag>*>(
        buf.data() + buf.size() - n - sizeof(data::ptr<flag>));
    point_to<mode::NONE>(*pointer, &buf.back());
    CHECK(is_accepted<flags, mode::DEEP_CHECK>(buf));
    buf.back() = 2U;
    CHECK(is_accepted<flags, mode::NONE>(buf));
    CHECK(!is_accepted<flags, mode::DEEP_CHECK>(buf));
    point_to<mode::NONE>(*pointer, &buf.back() + 1);
    CHECK(!is_accepted<flags, mode::DEEP_CHECK>(buf));
  }
}

// The same bytes are two valid numbers, but not a valid string.
TEST_CASE("DEEP_CHECK: a target is checked for every type") {
  auto const x = two_types{};
  auto buf = cista::serialize(x);
  auto* const r = root<two_types>(buf);
  auto* const as_name = reinterpret_cast<name*>(&r->target_);
  as_name->value_.h_.is_short_ = false;
  as_name->value_.h_.size_ = 5U;
  as_name->value_.h_.ptr_.offset_ = 1'000'000;

  point_to<mode::NONE>(r->first_, &r->target_);
  CHECK(is_accepted<two_types, mode::DEEP_CHECK>(buf));

  point_to<mode::NONE>(r->second_, &r->target_);
  CHECK(is_accepted<two_types, mode::NONE>(buf));
  CHECK(!is_accepted<two_types, mode::DEEP_CHECK>(buf));

  point_to<mode::NONE>(r->third_, &r->target_);
  CHECK(!is_accepted<two_types, mode::DEEP_CHECK>(buf));
  r->first_.offset_ = cista::NULLPTR_OFFSET;
  CHECK(!is_accepted<two_types, mode::DEEP_CHECK>(buf));
}

// The first targets are remembered in another way than the following ones.
TEST_CASE("DEEP_CHECK: many targets, each one for two types") {
  constexpr auto const kTargets = 4'000U;
  constexpr auto const kPointers = 3U * kTargets;

  auto x = many_targets{};
  x.targets_.resize(kTargets);
  for (auto& t : x.targets_) {
    auto const empty = name{};
    std::memcpy(static_cast<void*>(&t), &empty, sizeof(t));
  }
  x.as_numbers_.resize(kPointers);
  x.as_names_.resize(kPointers);
  auto buf = cista::serialize(x);
  auto* const r = cista::deserialize<many_targets>(buf);
  // Every target three times, in no particular order.
  auto const target = [&](unsigned const i) {
    return &r->targets_[(i * 7'919U) % kTargets];
  };
  for (auto i = 0U; i != kPointers; ++i) {
    point_to<mode::NONE>(r->as_numbers_[i], target(i));
    point_to<mode::NONE>(r->as_names_[i], target(i));
  }
  CHECK(is_accepted<many_targets, mode::DEEP_CHECK>(buf));

  // These bytes are two valid numbers, but not a valid string.
  for (auto const i : {0U, 1U, 40U, 1'000U, kTargets - 1U}) {
    CAPTURE(i);
    auto invalid = buf;
    auto* const as_name = reinterpret_cast<name*>(
        invalid.data() +
        (reinterpret_cast<std::uint8_t*>(target(i)) - buf.data()));
    as_name->value_.h_.is_short_ = false;
    as_name->value_.h_.size_ = 5U;
    as_name->value_.h_.ptr_.offset_ = 1'000'000;
    CHECK(is_accepted<many_targets, mode::NONE>(invalid));
    CHECK(!is_accepted<many_targets, mode::DEEP_CHECK>(invalid));
  }
}

// UNCHECKED: a target can be anywhere, also outside of the buffer. But the
// targets are still visited, and a ring must not be followed forever.
TEST_CASE("DEEP_CHECK: together with UNCHECKED") {
  constexpr auto const kUnchecked = mode::DEEP_CHECK | mode::UNCHECKED;

  auto x = ring{};
  for (auto i = 0U; i != 3U; ++i) {
    x.nodes_[i].id_ = i;
  }
  auto buf = cista::serialize(x);
  auto* const r = root<ring>(buf);
  for (auto i = 0U; i != 3U; ++i) {
    point_to<mode::NONE>(r->nodes_[i].next_, &r->nodes_[(i + 1U) % 3U]);
    point_to<mode::NONE>(r->nodes_[i].flag_, &r->flag_);
  }
  CHECK(cista::deserialize<ring, mode::DEEP_CHECK>(buf) == r);
  CHECK(cista::deserialize<ring, kUnchecked>(buf) == r);

  // Before and behind the buffer, wherever that is.
  auto const on_stack = flag{true};
  auto const on_heap = std::make_unique<flag>(flag{true});
  point_to<mode::NONE>(r->nodes_[0U].flag_, &on_stack);
  point_to<mode::NONE>(r->nodes_[1U].flag_, on_heap.get());
  CHECK_THROWS(cista::deserialize<ring, mode::DEEP_CHECK>(buf));
  CHECK(cista::deserialize<ring, kUnchecked>(buf) == r);
  for (auto i = 0U; i != 3U; ++i) {
    CHECK(r->nodes_[i].next_ == &r->nodes_[(i + 1U) % 3U]);
  }
  CHECK(r->nodes_[0U].flag_ == &on_stack);
  CHECK(r->nodes_[1U].flag_ == on_heap.get());
  CHECK(r->nodes_[2U].flag_ == &r->flag_);
}
