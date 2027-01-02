#pragma once

#include <chrono>
#include <complex>
#include <cstdint>
#include <cstring>
#include <algorithm>
#include <array>
#include <limits>
#include <memory>
#include <optional>
#include <tuple>
#include <vector>

#include "cista/aligned_alloc.h"
#include "cista/attributes.h"
#include "cista/buffer.h"
#include "cista/checked_arithmetic.h"
#include "cista/checksum.h"
#include "cista/cista_member_offset.h"
#include "cista/containers.h"
#include "cista/decay.h"
#include "cista/endian/conversion.h"
#include "cista/engine/byte_order.h"
#include "cista/engine/byte_range.h"
#include "cista/engine/container_model.h"
#include "cista/engine/ctrl_bytes.h"
#include "cista/engine/load_analysis.h"
#include "cista/engine/memory_target.h"
#include "cista/engine/overload_tags.h"
#include "cista/engine/padding.h"
#include "cista/engine/pointer_table.h"
#include "cista/engine/predict.h"
#include "cista/engine/prefetch.h"
#include "cista/engine/range_table.h"
#include "cista/engine/save_analysis.h"
#include "cista/engine/visited_objects.h"
#include "cista/exception.h"
#include "cista/force_inline.h"
#include "cista/free_self_allocated.h"
#include "cista/hash.h"
#include "cista/mmap.h"
#include "cista/mode.h"
#include "cista/offset_t.h"
#include "cista/reflection/backend.h"
#include "cista/reflection/for_each_field.h"
#include "cista/reflection/schema.h"
#include "cista/serialized_size.h"
#include "cista/strong.h"
#include "cista/targets/buf.h"
#include "cista/targets/file.h"
#include "cista/type_hash/static_type_hash.h"
#include "cista/type_hash/type_hash.h"
#include "cista/unused_param.h"
#include "cista/verify.h"

namespace cista {

// =============================================================================
// SERIALIZE
// -----------------------------------------------------------------------------
namespace detail {

// Bytes that belong to other members although they lie inside the object that
// is being serialized: a derived class may put its members into the tail
// padding of a base class. write_zeros leaves them alone. The nodes form a
// stack (nested objects), see protect_shared_bytes.
struct protected_bytes {
  bool contains(offset_t const x) const noexcept {
    for (auto const* p = this; p != nullptr; p = p->next_) {
      for (auto i = std::size_t{0U}; i != p->n_ranges_; ++i) {
        auto const from =
            p->pos_ + static_cast<offset_t>(p->ranges_[i].offset_);
        if (x >= from &&
            x < from + static_cast<offset_t>(p->ranges_[i].size_)) {
          return true;
        }
      }
    }
    return false;
  }

  byte_range const* ranges_;  // relative to pos_
  std::size_t n_ranges_;
  offset_t pos_;
  protected_bytes const* next_;
};

// What it takes to find the objects that pointers refer to.
template <bool TrackPointers>
struct pointer_tables {
  // Objects that a pointer can refer to, and where they are saved.
  pending_list objects_;

  // Pointers that are resolved at the end.
  //
  // In a buffer, these are all pointers up to the first indexed vector. If an
  // object is saved several times, the first one counts, so it makes no
  // difference if a pointer waits. But one to an element of an indexed vector
  // could find another object, which is saved later.
  //
  // In a file, they are the first ones, up to a limit: each needs 16 bytes of
  // memory, and saving to a file should not need much.
  pending_list pending_;
  std::size_t n_pending_{0U};  // only counted for a file

  // For pointers that do not wait. The first of them fills offsets_ with
  // objects_, and it gets all further objects.
  bool has_offsets_{false};
  cista::raw::hash_map<void const*, offset_t> offsets_;
  range_table vector_ranges_;

  // Out of line: most buffers do not need the table. If its code is a part of
  // the functions that save, the compiler keeps less of them in registers.
  CISTA_NEVER_INLINE void add_offset(void const* ptr, offset_t const pos) {
    offsets_.emplace(ptr, pos);
  }
};

template <>
struct pointer_tables<false> {};

// True if it does not matter in which order a target gets its bytes.
template <typename Target>
struct is_buffer : is_memory_target<Target> {};
template <typename Buf>
struct is_buffer<buf<Buf>> : std::true_type {};

}  // namespace detail

// TrackPointers: record where objects were written, so that non-owning
// pointers (raw pointers, offset_ptr) can be resolved. The top-level
// serialize() turns it off when the reflection engine proves that no such
// pointer is reachable from the root type.
template <typename Target, mode Mode, bool TrackPointers = true>
struct serialization_context : detail::pointer_tables<TrackPointers> {
  static constexpr auto const MODE = Mode;
  static constexpr auto const TRACK_POINTERS = TrackPointers;

  // The same without the modes that change the bytes of numbers and structs.
  using copies_numbers = serialization_context<
      Target, Mode & ~(mode::SERIALIZE_BIG_ENDIAN | mode::ZERO_PADDING),
      TrackPointers>;

  explicit serialization_context(Target& t) : t_{t} {}

  CISTA_FORCE_INLINE offset_t write(void const* ptr, std::size_t const size,
                                    std::size_t const alignment = 0) {
    if constexpr (is_mode_enabled(Mode, mode::ZERO_PADDING) &&
                  std::is_same_v<Target, buf<buffer>>) {
      auto const end = t_.size();
      auto const start = t_.write(ptr, size, alignment);
      std::fill(t_.base() + end, t_.addr(start), std::uint8_t{0U});
      return start;
    } else {
      return t_.write(ptr, size, alignment);
    }
  }

  template <typename T>
  CISTA_FORCE_INLINE void write(offset_t const pos, T const& val) {
    t_.write(static_cast<std::size_t>(pos), val);
  }

  template <typename T>
  CISTA_FORCE_INLINE bool resolve_pointer(offset_ptr<T> const& ptr,
                                          offset_t const pos,
                                          bool const add_pending = true) {
    return resolve_pointer(ptr.get(), pos, add_pending);
  }

  template <typename Ptr>
  CISTA_FORCE_INLINE bool resolve_pointer(Ptr ptr, offset_t const pos,
                                          bool const add_pending = true) {
    if (std::is_same_v<decay_t<remove_pointer_t<Ptr>>, void> && add_pending) {
      write(pos, convert_endian<MODE>(NULLPTR_OFFSET));
      return true;
    }
    if (ptr == nullptr) {
      write(pos, convert_endian<MODE>(NULLPTR_OFFSET));
      return true;
    }
    if (add_pending && can_wait()) {
      if constexpr (std::is_same_v<Target, file>) {
        ++this->n_pending_;
      }
      this->pending_.emplace_back(ptr_cast(ptr), pos);
      return true;
    }
    if (!this->has_offsets_) {
      this->has_offsets_ = true;
      this->objects_.for_each([&](pending_offset const& o) {
        this->add_offset(o.origin_ptr_, o.pos_);
      });
    }
    if (!this->offsets_.empty()) {
      if (auto const it = this->offsets_.find(ptr_cast(ptr));
          it != end(this->offsets_)) {
        write(pos, convert_endian<MODE>(it->second - pos));
        return true;
      }
    }
    if (auto const offset = resolve_vector_range_ptr(ptr); offset.has_value()) {
      write(pos, convert_endian<MODE>(*offset - pos));
      return true;
    }
    if (add_pending) {
      this->pending_.emplace_back(ptr_cast(ptr), pos);
      return true;
    }
    return false;
  }

  // True if a pointer can be resolved at the end, when all objects are known.
  CISTA_FORCE_INLINE bool can_wait() const {
    if constexpr (detail::is_buffer<Target>::value) {
      return this->vector_ranges_.empty();
    } else if constexpr (std::is_same_v<Target, file>) {
      constexpr auto const kMaxPending = std::size_t{1U} << 20U;  // 16 MB
      return !this->has_offsets_ && this->vector_ranges_.empty() &&
             this->n_pending_ != kMaxPending && t_.can_change_quickly();
    } else {
      return false;
    }
  }

  // After everything has been saved.
  void resolve_pending_pointers() {
    constexpr auto const is_buffer = detail::is_buffer<Target>::value;
    if constexpr (is_buffer || std::is_same_v<Target, file>) {
      if (is_buffer || !this->has_offsets_) {
        CISTA_INDETERMINATE auto const table =
            detail::pointer_table{this->objects_};
        // From here on, offsets_ is only for what the table does not have.
        this->has_offsets_ = true;
        this->pending_.for_each(
            [&](pending_offset const& p) {
              if (auto const* const o = table.find(p.origin_ptr_);
                  o != nullptr) {
                write(p.pos_, convert_endian<MODE>(o->pos_ - p.pos_));
              } else {
                resolve_at_end(p);
              }
            },
            [&](pending_offset const& p) { table.prefetch(p.origin_ptr_); });
        return;
      }
    }
    this->pending_.for_each(
        [&](pending_offset const& p) { resolve_at_end(p); });
  }

  void resolve_at_end(pending_offset const& p) {
    if (!resolve_pointer(p.origin_ptr_, p.pos_, false)) {
      write(p.pos_, convert_endian<MODE>(NULLPTR_OFFSET));
      printf("warning: dangling pointer at %" PRI_O " (origin=%p)\n", p.pos_,
             p.origin_ptr_);
    }
  }

  CISTA_FORCE_INLINE void add_object(void const* ptr, offset_t const pos) {
    if (this->has_offsets_) {
      this->add_offset(ptr, pos);
    } else {
      this->objects_.emplace_back(ptr, pos);
    }
  }

  template <typename Ptr>
  std::optional<offset_t> resolve_vector_range_ptr(Ptr ptr) {
    return this->vector_ranges_.offset_of(ptr_cast(ptr));
  }

  std::uint64_t checksum(offset_t const from) const {
    return t_.checksum(from);
  }

  detail::protected_bytes const* protected_{nullptr};
  Target& t_;
};

namespace detail {

// Protects the ranges while the object that contains them is serialized.
template <typename Ctx>
struct protect_shared_bytes {
  // False positive: the destructor takes the address of node_ out again.
#if defined(__GNUC__) && !defined(__clang__) && __GNUC__ >= 12
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdangling-pointer"
#endif
  protect_shared_bytes(Ctx& c, byte_range const* ranges, std::size_t const n,
                       offset_t const pos)
      : c_{c}, node_{ranges, n, pos, c.protected_} {
    if (n != 0U) {
      c_.protected_ = &node_;
    }
  }
#if defined(__GNUC__) && !defined(__clang__) && __GNUC__ >= 12
#pragma GCC diagnostic pop
#endif
  ~protect_shared_bytes() { c_.protected_ = node_.next_; }
  protect_shared_bytes(protect_shared_bytes const&) = delete;
  protect_shared_bytes& operator=(protect_shared_bytes const&) = delete;

  Ctx& c_;
  protected_bytes node_;
};

template <typename Target>
struct is_buf : std::false_type {};

template <typename Buf>
struct is_buf<buf<Buf>> : std::true_type {};

// True if the context saves to a cista::buf. It can be a context of the user,
// without a t_.
template <typename Ctx, typename = void>
struct saves_to_buf : std::false_type {};

template <typename Ctx>
struct saves_to_buf<Ctx, std::void_t<decltype(std::declval<Ctx&>().t_)>>
    : is_buf<decay_t<decltype(std::declval<Ctx&>().t_)>> {};

// Writes an array before its elements, which are changed later. There is one
// for each array, as long as its elements are visited.
template <typename Ctx, typename = void>
struct array_writer {
  CISTA_FORCE_INLINE offset_t write(Ctx& c, void const* ptr,
                                    std::size_t const size,
                                    std::size_t const alignment) {
    return c.write(ptr, size, alignment);
  }
  CISTA_FORCE_INLINE void finish(Ctx&) {}
};

// A file copies a large array in parts, when they are changed.
template <typename Ctx>
struct array_writer<Ctx,
                    std::enable_if_t<std::is_same_v<
                        decay_t<decltype(std::declval<Ctx&>().t_)>, file>>> {
  offset_t write(Ctx& c, void const* ptr, std::size_t const size,
                 std::size_t const alignment) {
    return c.t_.write(ptr, size, alignment, array_);
  }
  void finish(Ctx& c) { c.t_.finish(array_); }

  file_array array_;
};

// Not inlined: hardly any type needs it.
template <typename Ctx>
CISTA_NEVER_INLINE void write_zeros_at_unprotected(Ctx& c, offset_t pos,
                                                   std::size_t n) {
  for (; n != 0U; --n, ++pos) {
    if (!c.protected_->contains(pos)) {
      c.write(pos, std::uint8_t{0U});
    }
  }
}

// mode::ZERO_PADDING: bytes that carry no data are written as 0. Inlined: n is
// nearly always a constant, so one or two stores are left.
template <typename Ctx>
CISTA_FORCE_INLINE void write_zeros(Ctx& c, offset_t pos, std::size_t n) {
  if (c.protected_ != nullptr) {
    write_zeros_at_unprotected(c, pos, n);
    return;
  }
  auto const write = [&](auto const zeros) CISTA_LAMBDA_INLINE {
    if constexpr (saves_to_buf<Ctx>::value) {
      std::memcpy(c.t_.addr(pos), &zeros, sizeof(zeros));
    } else {
      c.write(pos, zeros);
    }
    pos += static_cast<offset_t>(sizeof(zeros));
  };
  if constexpr (saves_to_buf<Ctx>::value) {
    // One check for all writes.
    verify(c.t_.size() >= static_cast<std::size_t>(pos) + n,
           "out of bounds write");
  }
  for (; n >= sizeof(std::uint64_t); n -= sizeof(std::uint64_t)) {
    write(std::uint64_t{0U});
  }
  if ((n & 4U) != 0U) {
    write(std::uint32_t{0U});
  }
  if ((n & 2U) != 0U) {
    write(std::uint16_t{0U});
  }
  if ((n & 1U) != 0U) {
    write(std::uint8_t{0U});
  }
}

// Zeros the bytes from `from` to the next range, unless `from` is in a range.
template <typename Ctx, std::size_t N, std::size_t... I>
void zero_gap_at(Ctx& c, offset_t const pos, std::size_t const size,
                 std::array<byte_range, N> const& ranges,
                 std::size_t const from, std::index_sequence<I...>) {
  if (from < size && !(ranges[I].contains(from) || ...)) {
    auto to = size;
    ((to = ranges[I].offset_ > from ? std::min(to, ranges[I].offset_) : to),
     ...);
    write_zeros(c, pos + static_cast<offset_t>(from), to - from);
  }
}

// write_zeros for longer ranges whose size is only known at run time: at most
// two writes for less than 2 * Block bytes, instead of one per 8 bytes. In a
// file, every write is a seek, too. The last block may overlap the one before.
template <std::size_t Block, typename Ctx>
void write_zero_blocks(Ctx& c, offset_t const pos, std::size_t const n) {
  if constexpr (Block <= sizeof(std::uint64_t)) {
    write_zeros(c, pos, n);
  } else {
    if (n < Block) {
      write_zero_blocks<Block / 2U>(c, pos, n);
    } else if (c.protected_ != nullptr) {
      write_zeros(c, pos, n);
    } else {
      constexpr auto const zeros = std::array<std::uint8_t, Block>{};
      auto i = std::size_t{0U};
      for (; n - i >= Block; i += Block) {
        c.write(pos + static_cast<offset_t>(i), zeros);
      }
      if (i != n) {
        c.write(pos + static_cast<offset_t>(n - Block), zeros);
      }
    }
  }
}

template <typename Ctx, std::size_t N, std::size_t... I>
void zero_few_gaps(Ctx& c, offset_t const pos, std::size_t const size,
                   std::array<byte_range, N> const& ranges,
                   std::index_sequence<I...> const seq) {
  zero_gap_at(c, pos, size, ranges, 0U, seq);
  (zero_gap_at(c, pos, size, ranges, ranges[I].offset_ + ranges[I].size_, seq),
   ...);
}

// Zeros every byte of [pos, pos + size) that lies in none of the ranges.
template <typename Ctx, std::size_t N>
void zero_gaps(Ctx& c, offset_t const pos, std::size_t const size,
               std::array<byte_range, N> ranges) {
  if constexpr (N <= 8U) {
    // A gap can only begin where a range ends. Unrolled: the ranges are
    // constants after inlining, so only the writes are left.
    zero_few_gaps(c, pos, size, ranges, std::make_index_sequence<N>{});
  } else {
    std::sort(begin(ranges), end(ranges),
              [](byte_range const& a, byte_range const& b) {
                return a.offset_ < b.offset_;
              });
    auto cur = std::size_t{0U};
    for (auto const& r : ranges) {
      if (r.offset_ > cur) {
        write_zeros(c, pos + static_cast<offset_t>(cur), r.offset_ - cur);
      }
      cur = std::max(cur, r.offset_ + r.size_);
    }
    if (cur < size) {
      write_zeros(c, pos + static_cast<offset_t>(cur), size - cur);
    }
  }
}

// Writes n numbers (or characters) with converted endianness, several per
// write to the target.
template <typename Ctx, typename T>
void write_converted(Ctx& c, offset_t pos, T const* el, std::size_t n) {
  constexpr auto const block_size = std::size_t{64U};
  auto block =
      std::array<decltype(convert_endian_bits<Ctx::MODE>(*el)), block_size>{};
  for (; n >= block_size; n -= block_size, el += block_size) {
    for (auto i = std::size_t{0U}; i != block_size; ++i) {
      block[i] = convert_endian_bits<Ctx::MODE>(el[i]);
    }
    c.write(pos, block);
    pos += static_cast<offset_t>(sizeof(block));
  }
  for (; n != 0U; --n, ++el) {
    c.write(pos, convert_endian_bits<Ctx::MODE>(*el));
    pos += static_cast<offset_t>(sizeof(T));
  }
}

// The bytes of *origin that the members in a tuple of references occupy.
template <typename T, typename... Members>
std::array<byte_range, sizeof...(Members)> ranges_of(
    T const* origin, std::tuple<Members...> const& members) {
  auto const range = [&](auto const& member) {
    auto const offset = static_cast<std::size_t>(
        offset_between(origin, std::addressof(member)));
    // cista_members() can refer to anything, also outside of *origin.
    return offset < sizeof(T) ? byte_range{offset, sizeof(member)}
                              : byte_range{0U, 0U};
  };
  return std::apply(
      [&](auto const&... member) {
        return std::array<byte_range, sizeof...(Members)>{range(member)...};
      },
      members);
}

template <std::size_t N, std::size_t M, std::size_t... I, std::size_t... J>
std::array<byte_range, N + M> concat(std::array<byte_range, N> const& a,
                                     std::array<byte_range, M> const& b,
                                     std::index_sequence<I...>,
                                     std::index_sequence<J...>) {
  return {a[I]..., b[J]...};
}

template <std::size_t N, std::size_t M>
std::array<byte_range, N + M> concat(std::array<byte_range, N> const& a,
                                     std::array<byte_range, M> const& b) {
  return concat(a, b, std::make_index_sequence<N>{},
                std::make_index_sequence<M>{});
}

template <typename T>
auto unlisted_ranges_of(T const* origin) {
  return ranges_of(origin, const_cast<T*>(origin)->cista_unlisted_members());
}

// Calls fn(range) for the bytes inside a member at `from` that belong to a
// member of *origin that cista_members() does not list: the member would take
// them for its padding.
template <typename T, typename Member, typename Fn>
void for_each_unlisted_range(T const* origin, std::size_t const from, Fn&& fn) {
  CISTA_UNUSED_PARAM(origin)
  CISTA_UNUSED_PARAM(from)
  CISTA_UNUSED_PARAM(fn)
  if constexpr (!may_share_bytes<T>()) {
    // Nothing to do.
  } else if constexpr (knows_padding_v<T> && knows_padding_v<Member>) {
    if constexpr (!std::has_unique_object_representations_v<Member>) {
      for (auto const& p : padding_bytes<Member>()) {
        for (auto i = from + p.offset_; i != from + p.offset_ + p.size_; ++i) {
          if (i < sizeof(T) && !is_padding_byte<T>(i)) {
            fn(byte_range{i, 1U});
          }
        }
      }
    }
  } else if constexpr (has_unlisted_members_v<T>) {
    std::apply(
        [&](auto const&... range) {
          ((range.offset_ > from && range.offset_ < from + sizeof(Member)
                ? fn(range)
                : void()),
           ...);
        },
        unlisted_ranges_of(origin));
  } else if constexpr (std::is_base_of_v<Member, T>) {
    // Nobody knows: leave the bytes alone that can be the tail padding.
    constexpr auto const tail = std::min(alignof(Member) - 1U, sizeof(Member));
    fn(byte_range{from + sizeof(Member) - tail, tail});
  }
}

// Run-time version of shared_bytes_of, for types that are read without
// reflection and for cista_members() types: calls fn(range) for the bytes
// inside `member` that belong to other members of *origin (a base class in the
// list that cista_members() returns, [[no_unique_address]] members).
template <typename T, typename Member, typename Fn>
void for_each_shared_range(T const* origin, Member const* member, Fn&& fn) {
  auto const from = static_cast<std::size_t>(offset_between(origin, member));
  auto const to = from + sizeof(Member);
  for_each_ptr_field(*origin, [&](auto& other) {
    using Other =
        std::remove_cv_t<std::remove_pointer_t<decay_t<decltype(other)>>>;
    if constexpr (!std::is_empty_v<Other>) {
      auto const o_from =
          static_cast<std::size_t>(offset_between(origin, other));
      auto const o_to = o_from + sizeof(Other);
      if ((o_from > from ||
           (std::is_empty_v<Member> && o_from + sizeof(Other) > from)) &&
          o_from < to) {
        auto const start = std::max(from, o_from);
        fn(byte_range{start, std::min(to, o_to) - start});
      }
    }
  });
  if constexpr (has_cista_members_v<T>) {
    for_each_unlisted_range<T, Member>(origin, from, fn);
  }
}

// Mostly a constant after inlining: false.
template <typename T, typename Member>
bool has_shared_ranges(T const* origin, Member const* member) {
  auto r = false;
  for_each_shared_range(origin, member, [&](byte_range const&) { r = true; });
  return r;
}

template <typename T, typename Member>
std::vector<byte_range> find_shared_bytes(T const* origin,
                                          Member const* member) {
  auto r = std::vector<byte_range>{};
  for_each_shared_range(origin, member,
                        [&](byte_range const& x) { r.push_back(x); });
  return r;
}

// Zeros the padding r of an object at pos, except for bytes of its members.
template <typename Ctx, std::size_t N, std::size_t... I>
void zero_outside_members(Ctx& c, offset_t const pos, byte_range const r,
                          std::array<byte_range, N> const& members,
                          std::index_sequence<I...>) {
  auto const end = r.offset_ + r.size_;
  auto const at = pos + static_cast<offset_t>(r.offset_);
  if (((r.offset_ >= members[I].offset_ &&
        end <= members[I].offset_ + members[I].size_) ||
       ...)) {
    return;  // the padding of a member, which zeros it itself
  }
  if (((r.offset_ < members[I].offset_ + members[I].size_ &&
        members[I].offset_ < end) ||
       ...)) {
    auto const guard =
        protect_shared_bytes<Ctx>{c, members.data(), members.size(), pos};
    write_zeros(c, at, r.size_);
  } else {
    write_zeros(c, at, r.size_);
  }
}

// ZERO_PADDING for a cista_members() type: zeros the padding between the listed
// members (they zero their own), as far as it is known, see padding.h.
template <typename Ctx, typename T>
void zero_unlisted_padding(Ctx& c, T const* origin, offset_t const pos) {
  if constexpr (knows_padding_v<T>) {
    auto const members = ranges_of(origin, to_tuple(*origin));
    constexpr auto const seq =
        std::make_index_sequence<std::tuple_size_v<decltype(members)>>{};
#if CISTA_HAS_REFLECTION
    // As constants, unless there are too many: see lists_padding_v.
    if constexpr (!can_clear_padding_v<T> && lists_padding_v<T>) {
      template for (constexpr auto r : padding_v<T>) {
        zero_outside_members(c, pos, r, members, seq);
      }
      return;
    }
#endif
    for (auto const& r : padding_bytes<T>()) {
      zero_outside_members(c, pos, r, members, seq);
    }
  } else if constexpr (has_unlisted_members_v<T>) {
    auto const listed = ranges_of(origin, to_tuple(*origin));
    auto const unlisted = unlisted_ranges_of(origin);
    zero_gaps(c, pos, sizeof(T), concat(listed, unlisted));
  } else {
    CISTA_UNUSED_PARAM(c)
    CISTA_UNUSED_PARAM(origin)
    CISTA_UNUSED_PARAM(pos)
  }
}

// Serializes the member at `el`, but leaves the bytes in `shared` alone (they
// are relative to the object at parent_pos and belong to other members).
template <typename Ctx, typename Member, typename Ranges>
void serialize_protected(Ctx& c, Member const* el, offset_t const pos,
                         Ranges const& shared, offset_t const parent_pos) {
  auto const guard =
      protect_shared_bytes<Ctx>{c, shared.data(), shared.size(), parent_pos};
  serialize(c, el, pos);
}

template <typename Ctx, typename T>
void serialize_out_of_line(Ctx& c, T const* origin, offset_t const pos) {
  serialize(c, origin, pos);
}

// Serializes a member of a Parent.
template <typename Parent, typename Ctx, typename T>
CISTA_FORCE_INLINE void serialize_member(Ctx& c, T const* origin,
                                         offset_t const pos) {
  if constexpr (is_wide_v<Parent> && std::is_class_v<T>) {
    serialize_out_of_line(c, origin, pos);
  } else {
    serialize(c, origin, pos);
  }
}

#if CISTA_HAS_REFLECTION

// What no function that reads the members of a T can work with.
template <typename Ctx, typename T>
consteval void check_members() {
  constexpr auto const reference_error =
      std::string_view{type_scan_v<T>.reference_error_};
  static_assert(reference_error.empty(), reference_error);
  // Bit-fields are copied with the bytes of their object; their bit order
  // depends on the ABI, so they cannot be converted.
  static_assert(
      bit_fields_v<T>.size() == 0U || !endian_conversion_necessary<Ctx::MODE>(),
      "cista: bit-fields cannot be serialized with "
      "SERIALIZE_BIG_ENDIAN on this platform");
}

template <typename T>
consteval void check_cista_members() {
  static_assert(cista_members_error_v<T>.empty(), cista_members_error_v<T>);
}

// The members of T must not be the ones of a base class with functions of its
// own: see bypassed_base_error.
template <typename Ctx, typename T>
consteval void check_saved_bases() {
  if constexpr (type_scan_v<T>.inherits_members_) {
    static_assert(ser_bypassed_base_error_v<Ctx, T>.empty(),
                  ser_bypassed_base_error_v<Ctx, T>);
  }
}

template <typename Ctx, typename T>
consteval void check_loaded_bases() {
  if constexpr (type_scan_v<T>.inherits_members_) {
    static_assert(des_bypassed_base_error_v<Ctx, T>.empty(),
                  des_bypassed_base_error_v<Ctx, T>);
  }
}

// Zeros what the block copy of *origin has written although it is no data:
// the padding (ZERO_PADDING) and the members marked [[=cista::attr::skip]].
template <typename Ctx, typename T>
void clear_unserialized(Ctx& c, T const* origin, offset_t const pos) {
  if constexpr (zero_padding_v<Ctx>) {
    template for (constexpr auto r : direct_padding_v<T>) {
      write_zeros(c, pos + static_cast<offset_t>(r.offset_), r.size_);
    }
  }
  // Skipped members, except for the bytes that they share with others.
  template for (constexpr auto m : skipped_fields_v<T>) {
    if constexpr (!std::meta::is_bit_field(m)) {
      constexpr auto const& shared = shared_bytes_v<T, m>;
      auto const guard =
          protect_shared_bytes<Ctx>{c, shared.data(), shared.size(), pos};
      // Not sizeof: for a reference, that is the size of what it refers to.
      constexpr auto const bytes = extent_of(m);
      write_zeros(c, pos + static_cast<offset_t>(bytes.offset_), bytes.size_);
    }
  }
  // Bit-fields: only the bits of skipped bit-fields are cleared, and with
  // ZERO_PADDING the bits that belong to none.
  template for (constexpr auto b : bit_field_bytes_v<T>) {
    if constexpr (b.skipped_ ||
                  (zero_padding_v<Ctx> && b.keep_mask_ != 0xFFU)) {
      auto const byte =
          reinterpret_cast<std::uint8_t const*>(origin)[b.offset_];
      c.write(pos + static_cast<offset_t>(b.offset_),
              static_cast<std::uint8_t>(byte & b.keep_mask_));
    }
  }
}

// Direct member loop: verbatim members are skipped at compile time, the
// offsets of the others are constants.
template <typename Ctx, typename T>
CISTA_FORCE_INLINE void serialize_members(Ctx& c, T const* origin,
                                          offset_t const pos) {
  template for (constexpr auto m : fields_v<T>) {
    using Member = std::remove_cv_t<field_type_t<m>>;
    if constexpr (!ser_verbatim_v<Ctx, Member>) {
      constexpr auto const off =
          static_cast<offset_t>(std::meta::offset_of(m).bytes);
      if constexpr (needs_protection<Ctx, T, Member>()) {
        serialize_protected(c, &(origin->[:m:]), pos + off,
                            shared_bytes_v<T, m>, pos);
      } else {
        serialize_member<T>(c, &(origin->[:m:]), pos + off);
      }
    }
  }
}

#endif

// True if every gap between the members is padding, to be written as 0. Not for
// cista_members() types: they may leave members out on purpose.
// (Not a local constant: MSVC does not accept one in an `if constexpr` inside
// of a generic lambda.)
template <typename Ctx, typename T>
inline constexpr bool zeroes_all_gaps_v =
    zero_padding_v<Ctx> && !has_cista_members_v<T>;

// Without reflection, and for cista_members() types: the offsets, the shared
// bytes and the padding are found at run time.
template <typename Ctx, typename T>
CISTA_FORCE_INLINE void serialize_members_at_run_time(Ctx& c, T const* origin,
                                                      offset_t const pos) {
#if CISTA_HAS_REFLECTION
  if constexpr (is_cista_members_type_v<T>) {
    check_cista_members<T>();
  }
#endif
  if constexpr (zero_padding_v<Ctx> && has_cista_members_v<T>) {
    zero_unlisted_padding(c, origin, pos);
  }
  auto covered = std::size_t{0U};
  CISTA_UNUSED_PARAM(covered)
  for_each_ptr_field(*origin, [&](auto& member) CISTA_LAMBDA_INLINE {
    using Member = decay_t<std::remove_pointer_t<decay_t<decltype(member)>>>;
    auto const member_offset = offset_between(origin, member);
    if constexpr (zeroes_all_gaps_v<Ctx, T>) {
      auto const off = static_cast<std::size_t>(member_offset);
      if (off > covered) {
        write_zeros(c, pos + static_cast<offset_t>(covered), off - covered);
      }
      covered = std::max(covered, off + sizeof(*member));
    }
    if constexpr (!ser_verbatim_v<Ctx, Member>) {
      if constexpr (may_write_zeros<Ctx, Member>()) {
        if (has_shared_ranges(origin, member)) {
          serialize_protected(c, member, pos + member_offset,
                              find_shared_bytes(origin, member), pos);
          return;
        }
      }
      serialize_member<T>(c, member, pos + member_offset);
    }
  });
  if constexpr (zeroes_all_gaps_v<Ctx, T>) {
    if (covered < sizeof(T)) {
      write_zeros(c, pos + static_cast<offset_t>(covered), sizeof(T) - covered);
    }
  }
}

// True for elements that are saved as copies made by T::copy_clean (nodes of
// an rtree).
template <mode Mode, typename T, typename = void>
struct saved_as_clean_copy : std::false_type {};
template <mode Mode, typename T>
struct saved_as_clean_copy<
    Mode, T, std::void_t<decltype(T::template saved_as_clean_copy<Mode>())>>
    : std::bool_constant<T::template saved_as_clean_copy<Mode>()> {};

// Appends clean copies of the elements, in blocks. Returns where they start.
template <typename Ctx, typename T>
offset_t write_clean_copies(Ctx& c, T const* el, std::size_t const size) {
  if constexpr (saves_nothing_v<Ctx>) {
    return c.write(el, size * sizeof(T), alignof(T));
  } else if constexpr (is_buf<decay_t<decltype(c.t_)>>::value) {
    c.t_.make_room(alignof(T) + size * sizeof(T));
  }
  constexpr auto const block =
      std::max(std::size_t{1U}, (std::size_t{1U} << 20U) / sizeof(T));
  auto copies = std::vector<std::uint8_t>(std::min(block, size) * sizeof(T));
  auto start = offset_t{0};
  for (auto i = std::size_t{0U}; i < size; i += block) {
    auto const n = std::min(block, size - i);
    for (auto j = std::size_t{0U}; j != n; ++j) {
      el[i + j].copy_clean(copies.data() + j * sizeof(T));
    }
    auto const pos = c.write(copies.data(), n * sizeof(T),
                             i == 0U ? std::alignment_of_v<T> : 0U);
    if (i == 0U) {
      start = pos;
    }
  }
  return start;
}

// Serializes the elements of an array that has been copied to pos.
template <typename Ctx, typename T>
void serialize_elements(Ctx& c, T const* el, std::size_t const size,
                        offset_t const pos) {
  if constexpr (!ser_verbatim_v<Ctx, T>) {
    auto ahead = prefetcher<Ctx, T>{};
    for (auto i = std::size_t{0U}; i != size; ++i) {
      ahead.before(el, i, size);
      serialize(c, el + i,
                pos + static_cast<offset_t>(i * serialized_size<T>()));
    }
  } else {
    CISTA_UNUSED_PARAM(c)
    CISTA_UNUSED_PARAM(el)
    CISTA_UNUSED_PARAM(size)
    CISTA_UNUSED_PARAM(pos)
  }
}

// Saving to memory: copies the elements to pos and serializes them, one after
// the other. So an element is still in the L1 cache when its offsets are set.
// The size of the copy is a constant, which needs no call of memcpy().
template <typename Ctx, typename T>
void copy_and_serialize_elements(Ctx& c, T const* el, std::size_t size,
                                 offset_t pos) {
#if CISTA_HAS_REFLECTION
  if constexpr (ser_only_converts<Ctx, T>()) {
    auto const n =
        convert_elements<saved_byte_change_v<Ctx>>(c.t_.addr(pos), el, size);
    el += n;
    size -= n;
    pos += static_cast<offset_t>(n * serialized_size<T>());
  }
#endif
  if constexpr (std::is_arithmetic_v<T> && has_byte_order_v<T>) {
    write_converted(c, pos, el, size);
  } else {
    auto ahead = prefetcher<Ctx, T>{};
    for (auto i = std::size_t{0U}; i != size; ++i) {
      ahead.before(el, i, size);
      auto const to = pos + static_cast<offset_t>(i * serialized_size<T>());
      std::memcpy(c.t_.addr(to), static_cast<void const*>(el + i),
                  serialized_size<T>());
      serialize(c, el + i, to);
    }
  }
}

// Serializes elements that do not exist as T{}, where zeros have been written.
template <typename T, typename Ctx>
void serialize_empty_elements(Ctx& c, std::size_t const size,
                              offset_t const pos) {
  if constexpr (!ser_verbatim_v<Ctx, T>) {
    auto const empty = T{};
    for (auto i = std::size_t{0U}; i != size; ++i) {
      serialize(c, &empty,
                pos + static_cast<offset_t>(i * serialized_size<T>()));
    }
  } else {
    CISTA_UNUSED_PARAM(c)
    CISTA_UNUSED_PARAM(size)
    CISTA_UNUSED_PARAM(pos)
  }
}

}  // namespace detail

template <typename Ctx, typename T>
CISTA_FORCE_INLINE detail::generic_tag<T> serialize(Ctx& c, T const* origin,
                                                    offset_t const pos) {
  using Type = decay_t<T>;
  if constexpr (std::is_union_v<Type>) {
    static_assert(std::is_standard_layout_v<Type> &&
                  std::is_trivially_copyable_v<Type>);
    static_assert(!detail::holds_skipped_v<Type>,
                  "cista: a union is copied as it is, so a member marked "
                  "[[=cista::attr::skip]] inside of it would not be written "
                  "as 0; mark the union member skip, or implement serialize() "
                  "for the union");
  } else if constexpr (is_pointer_v<Type>) {
    if constexpr (!detail::saves_nothing_v<Ctx>) {
      c.resolve_pointer(*origin, pos);
    }
  } else if constexpr (is_indexed_v<Type>) {
    using Value = typename Type::value_type;
    if constexpr (Ctx::TRACK_POINTERS) {
      c.add_object(origin, pos);
    }
    if constexpr (!detail::ser_verbatim_v<Ctx, Value>) {
      serialize(c, static_cast<Value const*>(origin), pos);
    }
  } else if constexpr (std::is_array_v<Type>) {
    // C-array member (superset types).
    detail::serialize_elements(c, &(*origin)[0], std::extent_v<Type>, pos);
  } else if constexpr (!std::is_scalar_v<Type>) {
    static_assert(to_tuple_works_v<Type>, "Please implement custom serializer");
    static_assert(detail::portable_v<Type>,
                  "CISTA_PORTABLE: the C++17 backend cannot read this type "
                  "(more than 128 members, a base class, a C-array member or "
                  "[[=cista::attr::reflect]])");
#if CISTA_HAS_REFLECTION
    if constexpr (detail::is_reflected_aggregate_v<Type>) {
      detail::check_members<Ctx, Type>();
      detail::check_saved_bases<Ctx, Type>();
      detail::clear_unserialized(c, origin, pos);
      detail::serialize_members(c, origin, pos);
    } else
#endif
    {
#if CISTA_BACKEND == CISTA_BACKEND_PACKS
      static_assert(detail::has_cista_members_v<Type> ||
                        !detail::inherits_container_members<Type>::value,
                    "cista: the type inherits its members from a container, "
                    "which has serialization functions of its own: they would "
                    "not be called; make the container a member, or implement "
                    "cista_members() or serialize() for the type");
#endif
      detail::serialize_members_at_run_time(c, origin, pos);
    }
  } else if constexpr (detail::has_byte_order_v<Type> &&
                       endian_conversion_necessary<Ctx::MODE>()) {
    c.write(pos, convert_endian_bits<Ctx::MODE>(*origin));
  } else {
    CISTA_UNUSED_PARAM(origin)
    CISTA_UNUSED_PARAM(pos)
  }
  return detail::generic_tag<T>();
}

namespace detail {

// The memory layout of basic_vector and of a generic_string on the heap, with
// the pointer already replaced by its offset.
//
// A file gets the whole header with one write. In memory, the members are
// stored one by one, after one bounds check: GCC would assemble the header on
// the stack, and the processor has to wait before it can read it back with
// larger loads than it has been stored with.
template <typename SizeType>
struct vector_header {
  offset_t el_;
  SizeType used_size_, allocated_size_;
  bool self_allocated_;
  std::uint8_t fill_0_;
  std::uint16_t fill_1_;
  std::uint32_t fill_2_;

  // Not the fill bytes: they have been copied with the object.
  CISTA_FORCE_INLINE void store_to(std::uint8_t* const to) const {
    using Type = vector_header;
    std::memcpy(to + offsetof(Type, el_), &el_, sizeof(el_));
    std::memcpy(to + offsetof(Type, used_size_), &used_size_,
                sizeof(used_size_));
    std::memcpy(to + offsetof(Type, allocated_size_), &allocated_size_,
                sizeof(allocated_size_));
    std::memcpy(to + offsetof(Type, self_allocated_), &self_allocated_,
                sizeof(self_allocated_));
  }
};

struct string_header {
  bool is_short_, self_allocated_;
  std::uint16_t fill_;
  std::uint32_t size_;
  offset_t ptr_;
};

template <typename Ctx, typename Header>
CISTA_FORCE_INLINE void write_header(Ctx& c, offset_t const pos,
                                     Header const& header) {
  if constexpr (saves_to_memory_v<Ctx>) {
    header.store_to(c.t_.addr(pos));
  } else if constexpr (is_buf<decay_t<decltype(c.t_)>>::value) {
    verify(c.t_.size() >= static_cast<std::size_t>(pos) + sizeof(Header),
           "out of bounds write");
    header.store_to(c.t_.addr(pos));
  } else {
    c.write(pos, header);
  }
}

}  // namespace detail

template <typename Ctx, typename T, template <typename> typename Ptr,
          bool Indexed, typename TemplateSizeType>
detail::cista_overload<basic_vector<T, Ptr, Indexed, TemplateSizeType>>
serialize(Ctx& c, basic_vector<T, Ptr, Indexed, TemplateSizeType> const* origin,
          offset_t const pos) {
  using Type = basic_vector<T, Ptr, Indexed, TemplateSizeType>;

  auto const size = serialized_size<T>() * origin->used_size_;
  constexpr auto const writes_clean_copies =
      detail::saved_as_clean_copy<Ctx::MODE, T>::value;
  constexpr auto const copies_elements_later =
      detail::saves_to_memory_v<Ctx> && !detail::ser_verbatim_v<Ctx, T> &&
      !writes_clean_copies;
  constexpr auto const changes_elements =
      !detail::is_verbatim_integer_vector<Type, Ctx::MODE>::value &&
      !detail::ser_verbatim_v<Ctx, T> && !writes_clean_copies;
  auto start = NULLPTR_OFFSET;
  [[maybe_unused]] auto array = detail::array_writer<Ctx>{};
  if (!origin->empty()) {
    auto const* const el = static_cast<T const*>(origin->el_);
    if constexpr (writes_clean_copies) {
      start = detail::write_clean_copies(c, el, origin->used_size_);
    } else if constexpr (copies_elements_later) {
      start = c.t_.allocate(size, std::alignment_of_v<T>);
    } else if constexpr (changes_elements) {
      start = array.write(c, el, size, std::alignment_of_v<T>);
    } else {
      start = c.write(el, size, std::alignment_of_v<T>);
    }
  }

  auto const el_offset = convert_endian<Ctx::MODE>(
      start == NULLPTR_OFFSET ? start
                              : start - cista_member_offset(Type, el_) - pos);
  auto const used_size = convert_endian<Ctx::MODE>(origin->used_size_);
  using Header = detail::vector_header<typename Type::size_type>;
  if constexpr (sizeof(Header) == sizeof(Type) &&
                sizeof(origin->el_) == sizeof(offset_t) &&
                std::has_unique_object_representations_v<Header>) {
    // One write instead of four. Not for a header with padding (small size
    // types): it would write whatever is on the stack there.
    detail::write_header(
        c, pos,
        Header{el_offset, used_size, used_size, false, origin->__fill_0__,
               origin->__fill_1__, origin->__fill_2__});
  } else {
    c.write(pos + cista_member_offset(Type, el_), el_offset);
    c.write(pos + cista_member_offset(Type, allocated_size_), used_size);
    c.write(pos + cista_member_offset(Type, used_size_), used_size);
    c.write(pos + cista_member_offset(Type, self_allocated_), false);
    if constexpr (detail::zero_padding_v<Ctx>) {
      constexpr auto const range = [](offset_t const off, std::size_t const n) {
        return detail::byte_range{static_cast<std::size_t>(off), n};
      };
      detail::zero_gaps(
          c, pos, sizeof(Type),
          std::array{
              range(cista_member_offset(Type, el_), sizeof(origin->el_)),
              range(cista_member_offset(Type, allocated_size_),
                    sizeof(used_size)),
              range(cista_member_offset(Type, used_size_), sizeof(used_size)),
              range(cista_member_offset(Type, self_allocated_), 1U)});
    }
  }

  if constexpr (Indexed && Ctx::TRACK_POINTERS) {
    if (origin->el_ != nullptr) {
      c.vector_ranges_.emplace(origin->el_, vector_range{start, size});
    }
  }

  // Elements that are verbatim (for example integers that need no endian
  // conversion) were already copied in their complete serialized
  // representation by c.write above.
  if constexpr (copies_elements_later) {
    if (start != NULLPTR_OFFSET) {
      detail::copy_and_serialize_elements(c, static_cast<T const*>(origin->el_),
                                          origin->used_size_, start);
    }
  } else if constexpr (changes_elements) {
    if constexpr (std::is_arithmetic_v<T> && detail::has_byte_order_v<T>) {
      if (origin->el_ != nullptr) {
        detail::write_converted(c, start, static_cast<T const*>(origin->el_),
                                origin->used_size_);
      }
    } else if (origin->el_ != nullptr) {
      detail::serialize_elements(c, static_cast<T const*>(origin->el_),
                                 origin->used_size_, start);
    }
    array.finish(c);
  }
  return detail::overload_tag(origin);
}

template <typename Ctx, typename Ptr>
CISTA_FORCE_INLINE detail::cista_overload<generic_string<Ptr>> serialize(
    Ctx& c, generic_string<Ptr> const* origin, offset_t const pos) {
  using Type = generic_string<Ptr>;
  using CharT = typename Type::CharT;

  if (origin->is_short()) {
    if constexpr (sizeof(CharT) > 1U &&
                  endian_conversion_necessary<Ctx::MODE>()) {
      for (auto i = std::size_t{0U}; i != Type::short_length_limit; ++i) {
        c.write(pos + cista_member_offset(Type, s_.s_) +
                    static_cast<offset_t>(i * sizeof(CharT)),
                convert_endian<Ctx::MODE>(origin->s_.s_[i]));
      }
    }
    return detail::overload_tag(origin);
  }

  auto const start =
      (origin->h_.ptr_ == nullptr || origin->h_.size_ == 0U)
          ? NULLPTR_OFFSET
          // Aligned for the character type: before, wide characters could
          // land on an odd offset and the buffer failed the alignment check
          // on load. (No change for char: alignment 1.)
          : c.write(origin->data(), origin->h_.size_ * sizeof(CharT),
                    std::alignment_of_v<CharT>);
  if constexpr (sizeof(CharT) > 1U &&
                endian_conversion_necessary<Ctx::MODE>()) {
    if (start != NULLPTR_OFFSET) {
      detail::write_converted(c, start, origin->data(), origin->h_.size_);
    }
  }
  auto const ptr_offset = convert_endian<Ctx::MODE>(
      start == NULLPTR_OFFSET
          ? start
          : start - cista_member_offset(Type, h_.ptr_) - pos);
  auto const size = convert_endian<Ctx::MODE>(origin->h_.size_);
  if constexpr (sizeof(detail::string_header) == sizeof(Type) &&
                sizeof(origin->h_.ptr_) == sizeof(offset_t)) {
    // One write instead of three.
    c.write(pos, detail::string_header{false, false, origin->h_.__fill__, size,
                                       ptr_offset});
  } else {
    if constexpr (sizeof(Type) > sizeof(origin->h_)) {
      // The layout of a short string is longer than the one of a string on the
      // heap (pointers of 4 bytes). The bytes after it are not part of the
      // string: they may still hold the characters of a short string that it
      // was before.
      detail::write_zeros(c, pos + static_cast<offset_t>(sizeof(origin->h_)),
                          sizeof(Type) - sizeof(origin->h_));
    }
    c.write(pos + cista_member_offset(Type, h_.ptr_), ptr_offset);
    c.write(pos + cista_member_offset(Type, h_.size_), size);
    c.write(pos + cista_member_offset(Type, h_.self_allocated_), false);
  }
  return detail::overload_tag(origin);
}

template <typename Ctx, typename T, typename SizeType,
          template <typename> typename Vec, std::size_t Log2MaxEntriesPerBucket>
detail::cista_overload<
    dynamic_fws_multimap_base<T, SizeType, Vec, Log2MaxEntriesPerBucket>>
serialize(Ctx& c,
          dynamic_fws_multimap_base<T, SizeType, Vec,
                                    Log2MaxEntriesPerBucket> const* origin,
          offset_t const pos) {
  using Type =
      dynamic_fws_multimap_base<T, SizeType, Vec, Log2MaxEntriesPerBucket>;
  if constexpr (detail::zero_padding_v<Ctx>) {
    constexpr auto const range = [](offset_t const off,
                                    std::size_t const size) {
      return detail::byte_range{static_cast<std::size_t>(off), size};
    };
    detail::zero_gaps(
        c, pos, sizeof(Type),
        std::array{
            range(cista_member_offset(Type, index_), sizeof(origin->index_)),
            range(cista_member_offset(Type, data_), sizeof(origin->data_)),
            range(cista_member_offset(Type, free_buckets_),
                  sizeof(origin->free_buckets_)),
            range(cista_member_offset(Type, element_count_),
                  sizeof(origin->element_count_))});
  }
  serialize(c, &origin->index_, pos + cista_member_offset(Type, index_));
  serialize(c, &origin->data_, pos + cista_member_offset(Type, data_));
  serialize(c, &origin->free_buckets_,
            pos + cista_member_offset(Type, free_buckets_));
  serialize(c, &origin->element_count_,
            pos + cista_member_offset(Type, element_count_));
  return detail::overload_tag(origin);
}

template <typename Ctx, typename Ptr>
CISTA_FORCE_INLINE detail::cista_overload<generic_cstring<Ptr>> serialize(
    Ctx& c, generic_cstring<Ptr> const* origin, offset_t const pos) {
  using Type = generic_cstring<Ptr>;

  if (origin->is_short()) {
    return detail::overload_tag(origin);
  }

  const auto* data = origin->data();
  auto size = origin->size();
  std::string buf;
  if (!origin->is_owning()) {
    buf = origin->str();
    data = buf.data();
    size = static_cast<decltype(size)>(buf.size());
  }
  auto capacity = size + 1;

  auto const start = c.write(data, capacity);
  c.write(pos + cista_member_offset(Type, h_.ptr_),
          convert_endian<Ctx::MODE>(start - cista_member_offset(Type, h_.ptr_) -
                                    pos));
  serialize(c, &origin->h_.size_, pos + cista_member_offset(Type, h_.size_));
  c.write(pos + cista_member_offset(Type, h_.self_allocated_), false);
  c.write(pos + cista_member_offset(Type, h_.minus_one_),
          static_cast<char>(-1));
  return detail::overload_tag(origin);
}

template <typename Ctx, typename Ptr>
CISTA_FORCE_INLINE detail::cista_overload<basic_string<Ptr>> serialize(
    Ctx& c, basic_string<Ptr> const* origin, offset_t const pos) {
  serialize(c, static_cast<generic_string<Ptr> const*>(origin), pos);
  return detail::overload_tag(origin);
}

template <typename Ctx, typename Ptr>
CISTA_FORCE_INLINE detail::cista_overload<basic_string_view<Ptr>> serialize(
    Ctx& c, basic_string_view<Ptr> const* origin, offset_t const pos) {
  serialize(c, static_cast<generic_string<Ptr> const*>(origin), pos);
  return detail::overload_tag(origin);
}

template <typename Ctx, typename Ptr>
CISTA_FORCE_INLINE detail::cista_overload<basic_cstring<Ptr>> serialize(
    Ctx& c, basic_cstring<Ptr> const* origin, offset_t const pos) {
  serialize(c, static_cast<generic_cstring<Ptr> const*>(origin), pos);
  return detail::overload_tag(origin);
}

template <typename Ctx, typename T, typename Ptr>
detail::cista_overload<basic_unique_ptr<T, Ptr>> serialize(
    Ctx& c, basic_unique_ptr<T, Ptr> const* origin, offset_t const pos) {
  using Type = basic_unique_ptr<T, Ptr>;

  auto const start =
      origin->el_ == nullptr
          ? NULLPTR_OFFSET
          : c.write(origin->el_, serialized_size<T>(), std::alignment_of_v<T>);

  c.write(pos + cista_member_offset(Type, el_),
          convert_endian<Ctx::MODE>(
              start == NULLPTR_OFFSET
                  ? start
                  : start - cista_member_offset(Type, el_) - pos));
  c.write(pos + cista_member_offset(Type, self_allocated_), false);

  if (origin->el_ != nullptr) {
    if constexpr (Ctx::TRACK_POINTERS) {
      c.add_object(ptr_cast(origin->el_), start);
    }
    if constexpr (!detail::ser_verbatim_v<Ctx, T>) {
      serialize(c, ptr_cast(origin->el_), start);
    }
  }
  return detail::overload_tag(origin);
}

template <typename Ctx, typename T, template <typename> typename Ptr,
          typename GetKey, typename GetValue, typename Hash, typename Eq>
detail::cista_overload<hash_storage<T, Ptr, GetKey, GetValue, Hash, Eq>>
serialize(Ctx& c,
          hash_storage<T, Ptr, GetKey, GetValue, Hash, Eq> const* origin,
          offset_t const pos) {
  using Type = hash_storage<T, Ptr, GetKey, GetValue, Hash, Eq>;

  constexpr auto const changes_entries = !detail::ser_verbatim_v<Ctx, T> ||
                                         detail::zero_padding_v<Ctx> ||
                                         detail::holds_skipped_v<T>;
  [[maybe_unused]] auto array = detail::array_writer<Ctx>{};
  auto start = NULLPTR_OFFSET;
  if (origin->entries_ != nullptr) {
    auto const size = static_cast<std::size_t>(
        origin->capacity_ * serialized_size<T>() +
        (origin->capacity_ + 1 + Type::WIDTH) * sizeof(typename Type::ctrl_t));
    if constexpr (changes_entries) {
      start = array.write(c, origin->entries_, size, std::alignment_of_v<T>);
    } else {
      start = c.write(origin->entries_, size, std::alignment_of_v<T>);
    }
  }
  auto const ctrl_start =
      start == NULLPTR_OFFSET
          ? c.write(Type::empty_group(), 16U * sizeof(typename Type::ctrl_t),
                    std::alignment_of_v<typename Type::ctrl_t>)
          : start +
                static_cast<offset_t>(origin->capacity_ * serialized_size<T>());

  c.write(pos + cista_member_offset(Type, entries_),
          convert_endian<Ctx::MODE>(
              start == NULLPTR_OFFSET
                  ? start
                  : start - cista_member_offset(Type, entries_) - pos));
  c.write(pos + cista_member_offset(Type, ctrl_),
          convert_endian<Ctx::MODE>(
              ctrl_start == NULLPTR_OFFSET
                  ? ctrl_start
                  : ctrl_start - cista_member_offset(Type, ctrl_) - pos));

  c.write(pos + cista_member_offset(Type, self_allocated_), false);

  serialize(c, &origin->size_, pos + cista_member_offset(Type, size_));
  serialize(c, &origin->capacity_, pos + cista_member_offset(Type, capacity_));
  serialize(c, &origin->growth_left_,
            pos + cista_member_offset(Type, growth_left_));

  if constexpr (detail::zero_padding_v<Ctx>) {
    // The bytes after self_allocated_.
    constexpr auto const range = [](offset_t const off,
                                    std::size_t const size) {
      return detail::byte_range{static_cast<std::size_t>(off), size};
    };
    detail::zero_gaps(
        c, pos, sizeof(Type),
        std::array{
            range(cista_member_offset(Type, entries_),
                  sizeof(origin->entries_)),
            range(cista_member_offset(Type, ctrl_), sizeof(origin->ctrl_)),
            range(cista_member_offset(Type, size_), sizeof(origin->size_)),
            range(cista_member_offset(Type, capacity_),
                  sizeof(origin->capacity_)),
            range(cista_member_offset(Type, growth_left_),
                  sizeof(origin->growth_left_)),
            range(cista_member_offset(Type, self_allocated_), 1U)});
  }
  // A slot that is not in use holds what was there before: nothing, or an
  // entry that was erased, with the members that serialize() would write as 0.
  if constexpr (detail::zero_padding_v<Ctx> || detail::holds_skipped_v<T>) {
    if (origin->entries_ != nullptr) {
      for (auto i = 0U; i != origin->capacity_; ++i) {
        if (!Type::is_full(origin->ctrl_[i])) {
          detail::write_zeros(
              c, start + static_cast<offset_t>(i * serialized_size<T>()),
              serialized_size<T>());
        }
      }
    }
  }

  if constexpr (detail::ser_verbatim_v<Ctx, T> &&
                !detail::zero_padding_v<Ctx>) {
    // The entries were copied in their complete representation above.
  } else if (origin->entries_ != nullptr) {
    // Not const: a serialize() of the user could take a T*.
    auto* const entries = static_cast<T*>(origin->entries_);
    detail::for_each_full<false>(
        ptr_cast(origin->ctrl_), static_cast<std::size_t>(origin->capacity_),
        [&](std::size_t const i) {
          serialize(c, entries + i,
                    start + static_cast<offset_t>(i * serialized_size<T>()));
        });
  }
  array.finish(c);
  return detail::overload_tag(origin);
}

template <typename Ctx, typename Rep, typename Period>
detail::cista_overload<std::chrono::duration<Rep, Period>> serialize(
    Ctx& c, std::chrono::duration<Rep, Period> const* origin,
    offset_t const pos) {
  static_assert(sizeof(origin->count()) == sizeof(*origin));
  if constexpr (endian_conversion_necessary<Ctx::MODE>()) {
    c.write(pos, convert_endian<Ctx::MODE>(origin->count()));
  }
  return detail::overload_tag(origin);
}

template <typename Ctx, typename Clock, typename Dur>
detail::cista_overload<std::chrono::time_point<Clock, Dur>> serialize(
    Ctx& c, std::chrono::time_point<Clock, Dur> const* origin,
    offset_t const pos) {
  static_assert(sizeof(origin->time_since_epoch().count()) == sizeof(*origin));
  if constexpr (endian_conversion_necessary<Ctx::MODE>()) {
    c.write(pos, convert_endian<Ctx::MODE>(origin->time_since_epoch().count()));
  }
  return detail::overload_tag(origin);
}

// cista_members() of a bitvec lists the blocks only: the number of bits is
// written here.
template <typename Ctx, typename Vec, typename Key>
detail::cista_overload<basic_bitvec<Vec, Key>> serialize(
    Ctx& c, basic_bitvec<Vec, Key> const* origin, offset_t const pos) {
  using Type = basic_bitvec<Vec, Key>;
  detail::serialize_members_at_run_time(c, origin, pos);
  if constexpr (endian_conversion_necessary<Ctx::MODE>()) {
    c.write(pos + cista_member_offset(Type, size_),
            convert_endian<Ctx::MODE>(origin->size_));
  }
  return detail::overload_tag(origin);
}

template <typename Ctx, typename T>
CISTA_FORCE_INLINE detail::cista_overload<std::complex<T>> serialize(
    Ctx& c, std::complex<T> const* origin, offset_t const pos) {
  static_assert(sizeof(std::complex<T>) == 2U * sizeof(T));
  auto const* const parts = reinterpret_cast<T const*>(origin);
  serialize(c, &parts[0], pos);
  serialize(c, &parts[1], pos + static_cast<offset_t>(sizeof(T)));
  return detail::overload_tag(origin);
}

template <typename Ctx, std::size_t Size>
detail::cista_overload<bitset<Size>> serialize(Ctx& c,
                                               bitset<Size> const* origin,
                                               offset_t const pos) {
  serialize(c, &origin->blocks_, pos);
  return detail::overload_tag(origin);
}

template <typename Ctx, typename T, std::size_t Size>
detail::cista_overload<array<T, Size>> serialize(Ctx& c,
                                                 array<T, Size> const* origin,
                                                 offset_t const pos) {
  detail::serialize_elements(c, origin->data(), Size, pos);
  return detail::overload_tag(origin);
}

template <typename Ctx, typename A, typename B>
detail::cista_overload<pair<A, B>> serialize(Ctx& c, pair<A, B> const* origin,
                                             offset_t const pos) {
  using Type = decay_t<decltype(*origin)>;
  if constexpr (detail::zero_padding_v<Ctx>) {
    detail::zero_gaps(
        c, pos, sizeof(Type),
        std::array{detail::byte_range{static_cast<std::size_t>(
                                          cista_member_offset(Type, first)),
                                      sizeof(A)},
                   detail::byte_range{static_cast<std::size_t>(
                                          cista_member_offset(Type, second)),
                                      sizeof(B)}});
  }
  if constexpr (!detail::ser_verbatim_v<Ctx, A>) {
    serialize(c, &origin->first, pos + cista_member_offset(Type, first));
  }
  if constexpr (!detail::ser_verbatim_v<Ctx, B>) {
    serialize(c, &origin->second, pos + cista_member_offset(Type, second));
  }
  return detail::overload_tag(origin);
}

template <typename Ctx, typename A, typename B>
detail::cista_overload<std::pair<A, B>> serialize(Ctx& c,
                                                  std::pair<A, B> const* origin,
                                                  offset_t const pos) {
  using Type = decay_t<decltype(*origin)>;
  if constexpr (detail::zero_padding_v<Ctx>) {
    detail::zero_gaps(
        c, pos, sizeof(Type),
        std::array{detail::byte_range{static_cast<std::size_t>(
                                          cista_member_offset(Type, first)),
                                      sizeof(A)},
                   detail::byte_range{static_cast<std::size_t>(
                                          cista_member_offset(Type, second)),
                                      sizeof(B)}});
  }
  if constexpr (!detail::ser_verbatim_v<Ctx, A>) {
    serialize(c, &origin->first, pos + cista_member_offset(Type, first));
  }
  if constexpr (!detail::ser_verbatim_v<Ctx, B>) {
    serialize(c, &origin->second, pos + cista_member_offset(Type, second));
  }
  return detail::overload_tag(origin);
}

template <typename Ctx, typename... T>
detail::cista_overload<variant<T...>> serialize(Ctx& c,
                                                variant<T...> const* origin,
                                                offset_t const pos) {
  using Type = decay_t<decltype(*origin)>;
  if constexpr (endian_conversion_necessary<Ctx::MODE>()) {
    c.write(pos + cista_member_offset(Type, idx_),
            convert_endian<Ctx::MODE>(origin->idx_));
  }
  auto const offset = cista_member_offset(Type, storage_);
  if constexpr (detail::zero_padding_v<Ctx>) {
    // Everything but the index and the active alternative.
    auto active = std::size_t{0U};
    if (origin->idx_ != Type::NO_VALUE) {
      origin->apply([&](auto&& t) { active = sizeof(t); });
    }
    detail::zero_gaps(
        c, pos, sizeof(Type),
        std::array{
            detail::byte_range{
                static_cast<std::size_t>(cista_member_offset(Type, idx_)),
                sizeof(origin->idx_)},
            detail::byte_range{static_cast<std::size_t>(offset), active}});
  } else if constexpr ((detail::holds_skipped_v<T> || ...)) {
    // The storage after the active alternative can hold the rest of another
    // one, with the members that its serialize() would have written as 0.
    auto active = std::size_t{0U};
    if (origin->idx_ != Type::NO_VALUE) {
      origin->apply([&](auto&& t) { active = sizeof(t); });
    }
    detail::write_zeros(c, pos + offset + static_cast<offset_t>(active),
                        sizeof(origin->storage_) - active);
  }
  origin->apply([&](auto&& t) { serialize(c, &t, pos + offset); });
  return detail::overload_tag(origin);
}

template <typename Ctx, typename T>
detail::cista_overload<optional<T>> serialize(Ctx& c, optional<T> const* origin,
                                              offset_t const pos) {
  using Type = decay_t<decltype(*origin)>;

  if constexpr (detail::zero_padding_v<Ctx>) {
    detail::zero_gaps(
        c, pos, sizeof(Type),
        std::array{detail::byte_range{static_cast<std::size_t>(
                                          cista_member_offset(Type, valid_)),
                                      1U},
                   detail::byte_range{static_cast<std::size_t>(
                                          cista_member_offset(Type, storage_)),
                                      origin->valid_ ? sizeof(T) : 0U}});
  } else if constexpr (detail::holds_skipped_v<T>) {
    // The value that an empty optional held before, with the members that its
    // serialize() would have written as 0.
    if (!origin->valid_) {
      detail::write_zeros(c, pos + cista_member_offset(Type, storage_),
                          sizeof(T));
    }
  }
  if (origin->valid_) {
    serialize(c, &origin->value(), pos + cista_member_offset(Type, storage_));
  }
  return detail::overload_tag(origin);
}

template <typename Ctx, typename... T>
detail::cista_overload<tuple<T...>> serialize(Ctx& c, tuple<T...> const* origin,
                                              cista::offset_t const offset) {
  if constexpr (detail::zero_padding_v<Ctx>) {
    ::cista::apply(
        [&](auto&&... args) {
          detail::zero_gaps(
              c, offset, sizeof(tuple<T...>),
              std::array<detail::byte_range, sizeof...(T)>{detail::byte_range{
                  static_cast<std::size_t>(offset_between(origin, &args)),
                  sizeof(args)}...});
        },
        *origin);
  }
  ::cista::apply(
      [&](auto&&... args) {
        (serialize(c, &args, offset + offset_between(origin, &args)), ...);
      },
      *origin);
  return detail::overload_tag(origin);
}

template <typename Ctx, typename T, typename Tag>
detail::cista_overload<strong<T, Tag>> serialize(Ctx& c,
                                                 strong<T, Tag> const* origin,
                                                 cista::offset_t const offset) {
  serialize(c, &origin->v_, offset);
  return detail::overload_tag(origin);
}

constexpr offset_t integrity_start(mode const m) noexcept {
  offset_t start = 0;
  if (is_mode_enabled(m, mode::_RUNTIME_VERSION) ||
      is_mode_enabled(m, mode::WITH_STATIC_VERSION) ||
      is_mode_enabled(m, mode::WITH_SCHEMA_HASH) ||
      is_mode_enabled(m, mode::SKIP_VERSION)) {
    start += sizeof(std::uint64_t);
  }
  return start;
}

constexpr offset_t data_start(mode const m) noexcept {
  auto start = integrity_start(m);
  if (is_mode_enabled(m, mode::WITH_INTEGRITY) ||
      is_mode_enabled(m, mode::SKIP_INTEGRITY)) {
    start += sizeof(std::uint64_t);
  }
  return start;
}

template <typename T>
constexpr offset_t root_start(mode const m) noexcept {
  constexpr auto const kAlignment = static_cast<offset_t>(alignof(T));
  return (data_start(m) + kAlignment - 1) / kAlignment * kAlignment;
}

namespace detail {

template <mode Mode, bool TrackPointers, typename Target, typename T>
void serialize_root(Target& t, T& value) {
  CISTA_INDETERMINATE auto c =
      serialization_context<Target, Mode, TrackPointers>{t};

  if constexpr (std::is_same_v<Target, file>) {
    t.start_caching();
  }

  if constexpr (is_mode_enabled(Mode, mode::_RUNTIME_VERSION) ||
                is_mode_enabled(Mode, mode::WITH_STATIC_VERSION)) {
    static_assert(is_mode_enabled(Mode, mode::_RUNTIME_VERSION) ^
                      is_mode_enabled(Mode, mode::WITH_STATIC_VERSION),
                  "WITH_VERSION cannot be combined with WITH_STATIC_VERSION");

    if constexpr (is_mode_enabled(Mode, mode::_RUNTIME_VERSION)) {
      auto const h = convert_endian<Mode>(type_hash<decay_t<T>>());
      c.write(&h, sizeof(h));
    } else {
      constexpr auto const type_hash = static_type_hash<decay_t<T>>();
      auto const h = convert_endian<Mode>(type_hash);
      c.write(&h, sizeof(h));
    }
  }

  if constexpr (is_mode_enabled(Mode, mode::WITH_SCHEMA_HASH)) {
    static_assert(is_mode_disabled(Mode, mode::_RUNTIME_VERSION) &&
                      is_mode_disabled(Mode, mode::WITH_STATIC_VERSION),
                  "WITH_SCHEMA_HASH cannot be combined with WITH_VERSION or "
                  "WITH_STATIC_VERSION");
#if CISTA_HAS_REFLECTION
    auto const h = convert_endian<Mode>(schema_hash_v<decay_t<T>>);
    c.write(&h, sizeof(h));
#else
    static_assert(is_mode_disabled(Mode, mode::WITH_SCHEMA_HASH),
                  "WITH_SCHEMA_HASH needs reflection (GCC >= 16, -std=c++26 "
                  "-freflection); buffers written with it can be read "
                  "without reflection with SKIP_VERSION");
#endif
  }

  auto integrity_offset = offset_t{0};
  if constexpr (is_mode_enabled(Mode, mode::WITH_INTEGRITY) ||
                is_mode_enabled(Mode, mode::SKIP_INTEGRITY)) {
    auto const h = hash_t{};
    integrity_offset = c.write(&h, sizeof(h));
  }

  serialize(c, &value,
            c.write(&value, serialized_size<T>(),
                    std::alignment_of_v<decay_t<decltype(value)>>));

  if constexpr (TrackPointers) {
    if (!c.pending_.empty()) {
      c.resolve_pending_pointers();
    }
  }

  if constexpr (is_mode_enabled(Mode, mode::WITH_INTEGRITY) ||
                is_mode_enabled(Mode, mode::SKIP_INTEGRITY)) {
    auto const csum =
        c.checksum(integrity_offset + static_cast<offset_t>(sizeof(hash_t)));
    c.write(integrity_offset, convert_endian<Mode>(csum));
  }

  if constexpr (std::is_same_v<Target, file>) {
    t.flush();
  }
}

#if CISTA_HAS_REFLECTION

// Saves to the memory of the buffer, without its functions.
template <mode Mode, bool TrackPointers, typename Buf, typename T>
void serialize_to_memory(Buf& b, T& value) {
  auto t = memory_target<Buf>{b};
  if (t.capacity_ == 0U) {
    // A new buffer: count the bytes first, and get memory only once.
    auto size = size_target{
        static_cast<std::size_t>(root_start<std::remove_cv_t<T>>(Mode))};
    auto c = serialization_context<size_target, Mode, false>{size};
    serialize(c, &value,
              c.write(&value, serialized_size<T>(), std::alignment_of_v<T>));
    t.reserve(size.max_size());
  }
  serialize_root<Mode, TrackPointers>(t, value);
  t.finish();
}

#endif

// True if a file can take the place of a mapping of it to save a T: the
// functions of Cista do not care, but the ones of a user could.
template <typename TrackingContext, typename Target, typename T>
constexpr bool can_save_to_file() {
#if CISTA_HAS_REFLECTION && !defined(CISTA_NO_DIRECT_SAVE) && !defined(_WIN32)
  if constexpr (std::is_same_v<Target, buf<mmap>>) {
    return saved_by_cista_v<TrackingContext, T>;
  }
#endif
  return false;
}

// Saves to the file if it has to be mapped again in any case. Otherwise the
// pages can already be there, and then the mapping is faster.
template <mode Mode, bool TrackPointers, typename T>
void serialize_to_mapping(buf<mmap>& b, T& value) {
#ifndef _WIN32
  if (b.buf_.is_full()) {
    b.buf_.append_to_file(
        [&](file& f) { serialize_root<Mode, TrackPointers>(f, value); });
    return;
  }
#endif
  serialize_root<Mode, TrackPointers>(b, value);
}

}  // namespace detail

template <mode const Mode = mode::NONE, typename Target, typename T>
void serialize(Target& t, T& value) {
  // The walk asks for overloads with the tracking context: overloads for
  // serialization_context<Target, Mode>& accept no other. A type that has one
  // counts as unknown, which turns tracking on, so it is also called.
  using tracking_context = serialization_context<Target, Mode, true>;
  constexpr auto const track_pointers =
      detail::may_reach_raw_ptr_v<tracking_context, decay_t<T>>;
#if CISTA_HAS_REFLECTION
  // Only then can there be a type without a serializer.
  if constexpr (!detail::saved_by_cista_v<tracking_context, decay_t<T>>) {
    constexpr auto const error =
        detail::serializer_error_v<tracking_context, decay_t<T>>;
    static_assert(error.empty(), error);
  }
#endif
  if constexpr (detail::can_save_to_memory<tracking_context, Target,
                                           decay_t<T>>()) {
#if CISTA_HAS_REFLECTION
    detail::serialize_to_memory<Mode, track_pointers>(t.buf_, value);
#endif
  } else if constexpr (detail::can_save_to_file<tracking_context, Target,
                                                decay_t<T>>()) {
    detail::serialize_to_mapping<Mode, track_pointers>(t, value);
  } else {
    detail::serialize_root<Mode, track_pointers>(t, value);
  }
}

template <mode const Mode = mode::NONE, typename T>
byte_buf serialize(T& el) {
  auto b = buf{};
  serialize<Mode>(b, el);
  return std::move(b.buf_);
}

// =============================================================================
// DESERIALIZE
// -----------------------------------------------------------------------------
template <mode Mode>
struct deserialization_context {
  static constexpr auto const MODE = Mode;

  using in_native_order =
      deserialization_context<Mode & ~mode::SERIALIZE_BIG_ENDIAN>;

  deserialization_context(std::uint8_t const* from, std::uint8_t const* to)
      : from_{reinterpret_cast<intptr_t>(from)},
        to_{reinterpret_cast<intptr_t>(to)},
        unclaimed_{buffer_size()} {}

  std::size_t buffer_size() const {
    return to_ == 0U ? std::numeric_limits<std::size_t>::max()
                     : static_cast<std::size_t>(to_ - from_);
  }

  CISTA_FORCE_INLINE void claim(std::size_t const size) const {
    verify(size <= unclaimed_, "owned memory exceeds buffer");
    unclaimed_ -= size;
  }

  template <typename T>
  CISTA_FORCE_INLINE void convert_endian(T& el) const {
    if constexpr (sizeof(T) != 1U && endian_conversion_necessary<MODE>()) {
      // memcpy: the write can change any object in a crafted buffer. With an
      // assignment, the compiler may assume that objects of other types keep
      // their values, and skip checking them again.
      auto const converted = convert_endian_bits<MODE>(el);
      std::memcpy(static_cast<void*>(&el), &converted, sizeof(T));
    }
  }

  template <typename Ptr>
  CISTA_FORCE_INLINE void deserialize_ptr(Ptr** ptr) const {
    static_assert(sizeof(Ptr*) == sizeof(offset_t),
                  "raw pointers stay 32bit, so cista::raw doesn't work with "
                  "CISTA_64BIT_OFFSET on 32bit platforms: use cista::offset");
    if constexpr (is_mode_disabled(MODE, mode::UNCHECKED)) {
      is_modified_ = true;
    }
    auto const offset =
        reinterpret_cast<offset_t>(::cista::convert_endian<MODE>(*ptr));
    static_assert(is_mode_disabled(MODE, mode::_CONST),
                  "raw pointer deserialize is not const");
    auto* const target = offset == NULLPTR_OFFSET
                             ? nullptr
                             : reinterpret_cast<Ptr*>(checked_addition(
                                   reinterpret_cast<offset_t>(ptr), offset));
    std::memcpy(static_cast<void*>(ptr), &target, sizeof(target));
  }

  template <typename T>
  constexpr static std::size_t type_size() noexcept {
    using Type = decay_t<T>;
    if constexpr (std::is_same_v<Type, void>) {
      return 0U;
    } else {
      return sizeof(Type);
    }
  }

  template <typename T>
  CISTA_FORCE_INLINE void check_ptr(
      offset_ptr<T> const& el, std::size_t const size = type_size<T>()) const {
    if (el != nullptr) {
      check_ptr(el.get(), size);
    }
  }

  template <typename T>
  CISTA_FORCE_INLINE void check_ptr(
      T* el, std::size_t const size = type_size<T>()) const {
    if constexpr ((MODE & mode::UNCHECKED) == mode::UNCHECKED) {
      return;
    }

    if (el == nullptr || to_ == 0U) {
      return;
    }

    auto const pos = reinterpret_cast<intptr_t>(el);
    verify(pos >= from_, "underflow");
    verify(
        size < static_cast<std::size_t>(std::numeric_limits<intptr_t>::max()),
        "size out of bounds");
    verify(static_cast<intptr_t>(size) <= to_ - pos, "overflow");

    if constexpr (!std::is_same_v<std::remove_const_t<T>, void>) {
      verify((pos & static_cast<intptr_t>(std::alignment_of<decay_t<T>>() -
                                          1U)) == 0U,
             "ptr alignment");
    }
  }

  // Checks a memory block that an object owns, and claims it. el is a T* or an
  // offset_ptr<T>.
  template <typename Ptr>
  CISTA_FORCE_INLINE void check_block(Ptr const& el,
                                      std::size_t const size) const {
    check_ptr(el, size);
    claim(size);
  }

  // See predicting_context.
  void expect_gap(std::size_t) const {}
  static constexpr bool has_failed() { return false; }

  // See ordered_context.
  bool is_in_order() const { return false; }
  void leave_order() const {}

  static CISTA_FORCE_INLINE void check_bool(bool const& b) {
    auto const val = *reinterpret_cast<std::uint8_t const*>(&b);
    verify(val <= 1U, "valid bool");
  }

  // For self_allocated_: nothing in a buffer owns memory outside of it.
  CISTA_FORCE_INLINE void check_false(bool const& b, char const* msg) const {
    require(*reinterpret_cast<std::uint8_t const*>(&b) == 0U, msg);
  }

  CISTA_FORCE_INLINE void require(bool condition, char const* msg) const {
    if constexpr ((MODE & mode::UNCHECKED) == mode::UNCHECKED) {
      return;
    }

    verify(condition, msg);
  }

  struct task {
    void (*fn_)(void const*, void*);
    void* el_;
  };

  static constexpr auto const kMaxDepth = 32U;

  intptr_t from_, to_;
  std::size_t mutable unclaimed_;
  std::uint32_t mutable depth_{0U};
  bool mutable is_modified_{endian_conversion_necessary<Mode>()};
  std::vector<task> mutable tasks_;
};

template <mode Mode>
struct deep_check_context : public deserialization_context<Mode> {
  using parent = deserialization_context<Mode>;

  using parent::parent;

  template <typename Key>
  bool add_checked(void const* v) const {
    return visited_.template add<Key>(v);
  }

  template <typename T>
  bool enter(T const* owner) const {
    return !is_following_ptrs_ || add_checked<decay_t<T>>(owner);
  }

  bool mutable is_following_ptrs_{false};
  std::vector<typename parent::task> mutable ptrs_;
  detail::visited_objects mutable visited_{
      this->from_, this->to_ == 0U ? 0U : this->buffer_size()};
};

namespace detail {

// For a first pass that finds out if a second one is necessary.
//
// serialize() writes the memory blocks one after the other, and deserialize()
// visits them in the same order. If every block starts behind all the others so
// far, no two of them overlap. Then converting an object cannot change another
// one that has already been checked.
//
// Only if no function of the user takes part: see can_follow_order_v.
template <mode Mode>
struct ordered_context : public deserialization_context<Mode> {
  using parent = deserialization_context<Mode>;

  // The blocks are behind the root object.
  template <typename T>
  ordered_context(std::uint8_t const* from, std::uint8_t const* to,
                  T const* root)
      : parent{from, to}, next_{reinterpret_cast<std::uintptr_t>(root + 1)} {}

  template <typename Ptr>
  CISTA_FORCE_INLINE void check_block(Ptr const& el,
                                      std::size_t const size) const {
    using T = std::remove_pointer_t<decltype(ptr_cast(el))>;
    if (is_in_order_) {
      // Unsigned: a pointer in a crafted buffer can have any value.
      auto const pos = reinterpret_cast<std::uintptr_t>(ptr_cast(el));
      auto const gap = pos - next_;
      auto const room = static_cast<std::uintptr_t>(this->to_) - next_;
      if (gap <= room && size <= room - gap &&
          pos % std::alignment_of_v<T> == 0U) {
        next_ = pos + size;
        this->unclaimed_ -= size;
        return;
      }
      if (el != nullptr || size != 0U) {
        leave_order();
      }
    }
    parent::check_block(el, size);
  }

  bool is_in_order() const { return is_in_order_; }
  void leave_order() const { is_in_order_ = false; }

  std::uintptr_t mutable next_;  // the end of the last block
  bool mutable is_in_order_{true};
};

}  // namespace detail

template <typename T, mode const Mode = mode::NONE>
void check(std::uint8_t const* const from, std::uint8_t const* const to) {
  verify(to - from >= root_start<T>(Mode) + static_cast<offset_t>(sizeof(T)),
         "invalid range");

  if constexpr ((Mode & mode::_RUNTIME_VERSION) == mode::_RUNTIME_VERSION) {
    verify(convert_endian<Mode>(*reinterpret_cast<hash_t const*>(from)) ==
               type_hash<T>(),
           "invalid version");
  } else if constexpr ((Mode & mode::WITH_STATIC_VERSION) ==
                       mode::WITH_STATIC_VERSION) {
    constexpr auto const expected = static_type_hash<T>();
    verify(convert_endian<Mode>(*reinterpret_cast<hash_t const*>(from)) ==
               expected,
           "invalid static version");
  } else if constexpr ((Mode & mode::WITH_SCHEMA_HASH) ==
                       mode::WITH_SCHEMA_HASH) {
#if CISTA_HAS_REFLECTION
    constexpr auto const expected = schema_hash_v<std::remove_cv_t<T>>;
    verify(convert_endian<Mode>(*reinterpret_cast<hash_t const*>(from)) ==
               expected,
           "invalid schema hash");
#else
    static_assert(is_mode_disabled(Mode, mode::WITH_SCHEMA_HASH),
                  "WITH_SCHEMA_HASH needs reflection; read such buffers "
                  "with SKIP_VERSION");
#endif
  }

  if constexpr ((Mode & mode::WITH_INTEGRITY) == mode::WITH_INTEGRITY) {
    verify(convert_endian<Mode>(*reinterpret_cast<std::uint64_t const*>(
               from + integrity_start(Mode))) ==
               checksum(std::string_view{
                   reinterpret_cast<char const*>(from + data_start(Mode)),
                   static_cast<std::size_t>(to - from - data_start(Mode))}),
           "invalid checksum");
  }
}

// --- GENERIC ---
template <typename Ctx, typename T>
CISTA_FORCE_INLINE detail::generic_tag<T> check_state(Ctx const& c, T* el) {
  using Type = decay_t<T>;
  if constexpr (std::is_pointer_v<Type> && !std::is_same_v<Type, void*>) {
    c.check_ptr(*el);
  } else if constexpr (std::is_same_v<Type, bool>) {
    c.check_bool(*el);
  } else {
    CISTA_UNUSED_PARAM(c)
    CISTA_UNUSED_PARAM(el)
  }
  return detail::generic_tag<T>();
}

namespace detail {

// True if there is a function for a T that loading calls, not a generic one.
template <typename Ctx, typename T>
struct has_load_function
    : std::disjunction<overload_query::has_convert<Ctx, T>,
                       overload_query::has_check_state<Ctx, T>,
                       overload_query::has_recurse<Ctx, T>,
                       overload_query::has_deserialize<Ctx, T>> {};

// The parts of a mode for loading that also exist when saving.
constexpr mode saving_mode(mode const m) noexcept {
  return m & (mode::_RUNTIME_VERSION | mode::WITH_STATIC_VERSION |
              mode::WITH_SCHEMA_HASH | mode::WITH_INTEGRITY |
              mode::SERIALIZE_BIG_ENDIAN);
}

// True if there is a serialize() for a T, not the generic one. Loading does not
// know how the buffer was written, and a function can be limited to one target
// or mode: this asks for the targets of Cista, with what the mode for loading
// has in common with saving, with NONE, and with the mode for loading.
//
// The order matters: the question instantiates a function that returns auto,
// and no other question follows once a function is found. So the mode for
// loading, with flags that such a function may never have seen, comes last.
template <mode Mode, typename T>
struct has_serialize_in_mode
    : std::disjunction<
          overload_query::has_serialize<
              serialization_context<buf<byte_buf>, Mode>, T>,
          overload_query::has_serialize<serialization_context<file, Mode>, T>,
          overload_query::has_serialize<serialization_context<buf<mmap>, Mode>,
                                        T>> {};

template <typename Ctx, typename T>
struct has_save_function
    : std::disjunction<
          has_serialize_in_mode<saving_mode(Ctx::MODE), T>,
          has_serialize_in_mode<mode::NONE, T>,
          has_serialize_in_mode<
              Ctx::MODE & mode{~static_cast<std::underlying_type_t<mode>>(
                              mode::_CONST | mode::_PHASE_II)},
              T>> {};

// True if there is any function for a T. With one for loading, the question for
// serialize() is not asked: a serialize() that returns auto may not compile for
// the targets of Cista.
template <typename Ctx, typename T>
struct has_function
    : std::disjunction<has_load_function<Ctx, T>, has_save_function<Ctx, T>> {};

// False if nothing would load a T: Cista cannot read its members, and there is
// no function for it. Its pointers would be neither converted nor checked.
//
// With a serialize() of its own, a type is known to its author, who may have
// nothing to do when loading.
template <typename Ctx, typename T>
constexpr bool can_be_loaded() {
  if constexpr (!std::is_class_v<T> || to_tuple_works_v<T> || is_indexed_v<T> ||
                is_strong_v<T>) {
    return true;
  } else {
    return has_function<Ctx, T>::value;
  }
}

// True if the value of the strong<> T is visited like a member: to load it, or
// to free what it has allocated since (free_self_allocated_context). The
// generic convert_endian_and_ptr converts a strong integer itself. With any
// function of the user for the strong<> itself, the value is not visited.
template <typename Ctx, typename T>
constexpr bool visits_strong_value() {
  if constexpr (is_strong_v<T> && !std::numeric_limits<T>::is_integer) {
    // The functions of the user are for loading: ask with a context for it.
    using load_context = std::conditional_t<
        std::is_same_v<std::remove_const_t<Ctx>, free_self_allocated_context>,
        deserialization_context<mode::NONE>, std::remove_const_t<Ctx>>;
    return !has_function<load_context, T>::value;
  } else {
    return false;
  }
}

// True if the value of the strong<> T, a floating point number or an enum, is
// not visited, but has a byte order: the generic convert_endian_and_ptr
// converts it, like a strong integer.
template <typename Ctx, typename T>
constexpr bool converts_strong_value() {
  if constexpr (is_strong_v<T> && !std::numeric_limits<T>::is_integer) {
    return has_byte_order_v<typename T::value_t> &&
           !visits_strong_value<Ctx, T>();
  } else {
    return false;
  }
}

}  // namespace detail

template <typename Ctx, typename T>
CISTA_FORCE_INLINE detail::generic_tag<T> convert_endian_and_ptr(Ctx const& c,
                                                                 T* el) {
  using Type = decay_t<T>;
  if constexpr (std::is_pointer_v<Type>) {
    c.deserialize_ptr(el);
  } else if constexpr (detail::has_byte_order_v<Type>) {
    c.convert_endian(*el);
  } else if constexpr (detail::converts_strong_value<Ctx, Type>()) {
    c.convert_endian(el->v_);
  } else {
    CISTA_UNUSED_PARAM(c)
    CISTA_UNUSED_PARAM(el)
  }
  return detail::generic_tag<T>();
}

template <typename Ctx, typename T>
CISTA_FORCE_INLINE detail::generic_tag<T> deserialize(Ctx const& c, T* el);

// DEEP_CHECK visits the target of a non-owning pointer later: a long chain of
// pointers must not use up the stack.
template <typename Ctx, typename T>
void follow_ptr(Ctx const& c, T* target) {
  if constexpr (std::is_void_v<T>) {
    CISTA_UNUSED_PARAM(c)
    CISTA_UNUSED_PARAM(target)
  } else {
    if (target != nullptr &&
        c.template add_checked<decay_t<T> const*>(target)) {
      c.ptrs_.push_back({[](void const* ctx, void* x) {
                           deserialize(*static_cast<Ctx const*>(ctx),
                                       static_cast<T*>(x));
                         },
                         const_cast<void*>(static_cast<void const*>(target))});
    }
  }
}

template <typename Ctx, typename T, typename Fn>
CISTA_FORCE_INLINE detail::generic_tag<T> recurse(Ctx& c, T* el, Fn&& fn) {
  using Type = decay_t<T>;
  if constexpr (is_indexed_v<Type>) {
    fn(static_cast<typename T::value_type*>(el));
  } else if constexpr (detail::visits_strong_value<Ctx, Type>()) {
    fn(&el->v_);
  } else if constexpr (to_tuple_works_v<Type>) {
#if CISTA_BACKEND == CISTA_BACKEND_PACKS
    static_assert(detail::has_cista_members_v<Type> ||
                      !detail::inherits_container_members<Type>::value,
                  "cista: the type inherits its members from a container, "
                  "which has serialization functions of its own: they would "
                  "not be called; make the container a member, or implement "
                  "cista_members() or the functions for the type");
#endif
    for_each_ptr_field(*el, [&](auto& f) CISTA_LAMBDA_INLINE { fn(f); });
  } else if constexpr (is_mode_enabled(Ctx::MODE,
                                       mode::DEEP_CHECK | mode::_PHASE_II) &&
                       std::is_pointer_v<Type>) {
    CISTA_UNUSED_PARAM(fn)
    follow_ptr(c, *el);
  } else {
    CISTA_UNUSED_PARAM(c)
    CISTA_UNUSED_PARAM(el)
    CISTA_UNUSED_PARAM(fn)
  }
  return detail::generic_tag<T>();
}

namespace detail {

template <typename Ctx, typename T>
CISTA_FORCE_INLINE void deserialize_checked(Ctx const& c, T* el);

template <typename Ctx, typename T>
CISTA_FORCE_INLINE void deserialize_children(Ctx const& c, T* el);

// The children of a container that can contain itself. Not forced inline: a
// recursion cannot be. The keyword is for GCC, which inlines larger functions
// with it.
template <typename Ctx, typename T>
inline void deserialize_elements_of(Ctx const& c, T* el) {
  deserialize_children(c, el);
}

template <typename Ctx, typename T>
void deserialize_deferred(Ctx const& c, T* el);

template <typename Ctx, typename T>
constexpr bool skips_children() {
  return is_verbatim_integer_vector<T, Ctx::MODE>::value ||
         des_skip_children<Ctx, T>();
}

template <typename Ctx, typename T>
constexpr void check_can_be_loaded() {
#if CISTA_HAS_REFLECTION
  if constexpr (!can_be_loaded<Ctx, T>()) {
    static_assert(can_be_loaded<Ctx, T>(), loader_error_v<Ctx, T>);
  }
#else
  static_assert(can_be_loaded<Ctx, T>(),
                "cista: the type cannot be loaded, because its members cannot "
                "be read; implement cista_members() or deserialize() for it, "
                "or an empty check_state() if loading has nothing to do");
#endif
}

// Deserializes a child of a Parent whose own checks have passed.
template <typename Parent, typename Ctx, typename T>
CISTA_FORCE_INLINE void deserialize_child(Ctx const& c, T* el);

// The same as a function that the compiler does not have to inline.
template <typename Parent, typename Ctx, typename T>
void deserialize_child_out_of_line(Ctx const& c, T* el) {
  deserialize_child<Parent>(c, el);
}

// Deserializes a member of a Struct. ("Checked" has the same meaning for every
// struct, so that its members share their functions: member_of_struct.)
template <typename Struct, typename Ctx, typename T>
CISTA_FORCE_INLINE void deserialize_member(Ctx const& c, T* el) {
  if constexpr (is_wide_v<Struct> && std::is_class_v<T>) {
    deserialize_child_out_of_line<member_of_struct>(c, el);
  } else {
    deserialize_child<member_of_struct>(c, el);
  }
}

template <typename Parent, typename Ctx, typename T>
CISTA_FORCE_INLINE void deserialize_child(Ctx const& c, T* el) {
  if constexpr (std::is_void_v<T> || !des_children_checked_v<Ctx, Parent>) {
    deserialize(c, el);
  } else if constexpr (calls_generic_deserialize_v<Ctx, T>) {
    deserialize_checked(c, el);
  } else {
    deserialize(c, el);  // a user overload
  }
}

// Converts a pointer member of a Cista container. Object says whether the
// container itself is known to lie in the buffer: the engine has checked it
// (object_checked), a user who calls convert_endian_and_ptr directly may not
// have (object_unchecked).
template <typename Ctx, typename T, typename Object>
CISTA_FORCE_INLINE void convert_own_ptr(Ctx const& c, T* el, Object) {
  if constexpr (std::is_same_v<Object, object_unchecked>) {
    c.check_ptr(el);
  }
  convert_endian_and_ptr(c, el);
}

// True if the bytes of n bools are all 0 or 1. Looks at 32 of them at a time,
// and at the last 8 in one piece, even if some have had their turn.
inline bool are_valid_bools(bool const* const first,
                            std::size_t const n) noexcept {
  auto const* const bytes = reinterpret_cast<std::uint8_t const*>(first);
  if (n < 8U) {
    for (auto i = std::size_t{0U}; i != n; ++i) {
      if (bytes[i] > 1U) {
        return false;
      }
    }
    return true;
  }
  auto i = std::size_t{0U};
  auto bits = std::uint64_t{0U};  // all bits that are set
#if defined(__GNUC__)
  using block = std::uint64_t __attribute__((vector_size(16)));
  if (n >= 2U * sizeof(block)) {
    auto x = block{};
    auto y = block{};
    for (; n - i >= 2U * sizeof(block); i += 2U * sizeof(block)) {
      block next[2];
      std::memcpy(next, bytes + i, sizeof(next));
      x |= next[0];
      y |= next[1];
    }
    x |= y;
    bits = x[0] | x[1];
  }
#endif
  auto next = std::uint64_t{0U};
  for (; n - i > sizeof(next); i += sizeof(next)) {
    std::memcpy(&next, bytes + i, sizeof(next));
    bits |= next;
  }
  std::memcpy(&next, bytes + n - sizeof(next), sizeof(next));
  return ((bits | next) & 0xFEFEFEFEFEFEFEFEULL) == 0U;
}

// True if loading has nothing to do for a bool but to check its value, and may
// do this for many of them at once: there is no function of the user for it.
template <typename Ctx>
inline constexpr bool checks_bools_at_once_v =
#if defined(CISTA_NO_CHECK_ELISION)
    false;
#else
    is_mode_disabled(Ctx::MODE, mode::UNCHECKED) &&
    !has_load_function<Ctx, bool>::value;
#endif

// What deserialize_children() passes to recurse(): loads one child of a Parent.
// It has a name so that Cista's own recurse() can recognize it.
template <typename Ctx, typename Parent>
struct child_loader {
  template <typename T>
  CISTA_FORCE_INLINE void operator()(T* el) const {
    if constexpr (has_user_load_hooks_v<Ctx, Parent> ||
                  !des_verbatim_v<Ctx, T>) {
      if constexpr (is_wide_v<Parent> && std::is_class_v<T>) {
#if CISTA_HAS_REFLECTION
        deserialize_child_out_of_line<Parent>(c_, el);
#else
        // Nothing depends on the parent: share the function.
        deserialize_child_out_of_line<member_of_struct>(c_, el);
#endif
      } else {
        deserialize_child<Parent>(c_, el);
      }
    }
  }

  // The same for n elements in a row.
  CISTA_FORCE_INLINE void load_bools(bool const* const first,
                                     std::size_t const n) const {
    if constexpr (!des_children_checked_v<Ctx, Parent>) {
      c_.check_ptr(first, n * sizeof(bool));
    }
    verify(are_valid_bools(first, n), "valid bool");
  }

  Ctx const& c_;
};

template <typename Fn, typename T>
inline constexpr bool loads_bools_at_once_v = false;
template <typename Ctx, typename Parent>
inline constexpr bool loads_bools_at_once_v<child_loader<Ctx, Parent>, bool> =
    checks_bools_at_once_v<Ctx>;

// Deserializes the elements of an array inside of an object that has been
// checked.
template <typename Ctx, typename T>
CISTA_FORCE_INLINE void deserialize_elements(Ctx const& c, T* el,
                                             std::size_t const n) {
  if constexpr (!des_verbatim_v<Ctx, T>) {
    for (auto i = std::size_t{0U}; i != n; ++i) {
      deserialize_child<T[1]>(c, el + i);
    }
  } else {
    CISTA_UNUSED_PARAM(c)
    CISTA_UNUSED_PARAM(el)
    CISTA_UNUSED_PARAM(n)
  }
}

}  // namespace detail

template <typename Ctx, typename T>
CISTA_FORCE_INLINE detail::generic_tag<T> deserialize(Ctx const& c, T* el) {
  if constexpr (detail::checks_object_v<decay_t<T>>) {
    c.check_ptr(el);
  }
  detail::deserialize_checked(c, el);
  return detail::generic_tag<T>();
}

#if CISTA_HAS_REFLECTION
namespace detail {

// The members of *el lie inside *el, whoever overloads its hooks.
template <typename Ctx, typename T>
CISTA_FORCE_INLINE void deserialize_members(Ctx const& c, T* el) {
  template for (constexpr auto m : fields_v<T>) {
    if constexpr (!des_verbatim_v<Ctx, field_type_t<m>>) {
      deserialize_member<T>(c, &(el->[:m:]));
    }
  }
}

// The checks that annotations on the members of T ask for.
template <typename Ctx, typename T>
CISTA_FORCE_INLINE void check_enum_members(Ctx const& c, T const& el) {
  template for (constexpr auto m : checked_enum_members_v<T>) {
    constexpr auto const checks = enum_member_checks(m, has_cista_members_v<T>);
    if constexpr (std::meta::is_bit_field(m)) {
      check_enum<checks>(
          c, static_cast<std::remove_cv_t<field_type_t<m>>>(el.[:m:]));
    } else {
      check_enum<checks>(c, el.[:m:]);
    }
  }
}

// serialize() has written zeros for [[=cista::attr::skip]] members. (They are
// not cleared here: the buffer can be read-only.)
template <typename Ctx, typename T>
CISTA_FORCE_INLINE void check_skipped_members(Ctx const& c, T const& el) {
  auto const* const bytes =
      reinterpret_cast<std::uint8_t const*>(std::addressof(el));
  template for (constexpr auto r : skipped_bytes_v<T>) {
    auto bits = std::uint8_t{0U};
    for (auto i = r.offset_; i != r.offset_ + r.size_; ++i) {
      bits = static_cast<std::uint8_t>(bits | bytes[i]);
    }
    c.require(bits == 0U, "skipped member is not zero");
  }
  template for (constexpr auto b : bit_field_bytes_v<T>) {
    if constexpr (b.skipped_) {
      c.require((bytes[b.offset_] & ~b.keep_mask_ & 0xFFU) == 0U,
                "skipped member is not zero");
    }
  }
}

}  // namespace detail
#endif

// *el lies inside the buffer and is aligned.
template <typename Ctx, typename T>
CISTA_FORCE_INLINE void detail::deserialize_checked(Ctx const& c, T* el) {
  using Type = decay_t<T>;
  if constexpr (std::is_array_v<Type>) {
    // C-array member: element by element. The generic hooks cannot be
    // instantiated for an array type.
    if constexpr (!detail::des_verbatim_v<Ctx, std::remove_extent_t<Type>>) {
      for (auto& entry : *el) {
        detail::deserialize_child<Type>(c, &entry);
      }
    }
  } else {
    detail::check_can_be_loaded<Ctx, Type>();
    if constexpr (detail::can_contain_itself<Type>::value &&
                  is_mode_enabled(Ctx::MODE, mode::_PHASE_II)) {
      if (!c.enter(el)) {
        return;
      }
    }
    if constexpr (is_mode_disabled(Ctx::MODE, mode::_PHASE_II)) {
      if constexpr (detail::converts_own_fields_v<Ctx, Type>) {
        convert_own_fields(c, el, detail::object_checked{});
      } else {
        convert_endian_and_ptr(c, el);
      }
    }
    if constexpr (is_mode_disabled(Ctx::MODE, mode::UNCHECKED)) {
      check_state(c, el);
    }
#if CISTA_HAS_REFLECTION
    if constexpr (detail::des_enum_type_checks_v<Ctx, Type>) {
      using value_t = detail::enum_value<Type>;
      detail::check_enum<detail::enum_type_checks_v<typename value_t::type>>(
          c, value_t::get(*el));
    }
#endif
    if constexpr (detail::can_contain_itself<Type>::value &&
                  is_mode_disabled(Ctx::MODE, mode::UNCHECKED) &&
                  !detail::skips_children<Ctx, Type>()) {
      // Deeply nested data must not use up the stack.
      if (c.depth_ == Ctx::kMaxDepth) {
        c.leave_order();
        c.tasks_.push_back({[](void const* ctx, void* x) {
                              detail::deserialize_deferred(
                                  *static_cast<Ctx const*>(ctx),
                                  static_cast<T*>(x));
                            },
                            const_cast<void*>(static_cast<void const*>(el))});
        return;
      }
      ++c.depth_;
      detail::deserialize_elements_of(c, el);
      --c.depth_;
    } else if constexpr (detail::can_contain_itself<Type>::value) {
      detail::deserialize_elements_of(c, el);
    } else {
      detail::deserialize_children(c, el);
    }
  }
}

template <typename Ctx, typename T>
CISTA_FORCE_INLINE void detail::deserialize_children(Ctx const& c, T* el) {
  using Type = decay_t<T>;
  // A container's check_state validates its complete element buffer and
  // its alignment, and the check_ptr of a struct covers all its members.
  // Children that need no conversion, no check and no visit are skipped.
  if constexpr (detail::skips_children<Ctx, Type>()) {
#if CISTA_HAS_REFLECTION
  } else if constexpr (detail::is_generic_recurse_v<Ctx, Type> &&
                       !is_indexed_v<Type> &&
                       detail::is_reflected_aggregate_v<Type>) {
    detail::check_members<Ctx, Type>();
    detail::check_loaded_bases<Ctx, Type>();
    detail::deserialize_members(c, el);
  } else if constexpr (detail::reorders_elements_v<Ctx, Type> &&
                       !detail::has_user_load_hooks_v<Ctx, Type>) {
    auto* const elements = ptr_cast(el->el_);
    auto const n = static_cast<std::size_t>(el->used_size_);
    auto const n_done =
        detail::convert_elements<detail::byte_change::reverse_numbers>(
            elements, elements, n);
    detail::deserialize_elements(c, elements + n_done, n - n_done);
#endif
  } else {
    // With a user overload for Type, nobody has checked the children yet:
    // then even verbatim ones are visited, for their bounds check.
    recurse(c, el, detail::child_loader<Ctx, Type>{c});
  }
#if CISTA_HAS_REFLECTION
  // Last: the conversion of a member could have changed another one.
  if constexpr (detail::is_cista_members_type_v<Type>) {
    detail::check_cista_members<Type>();
  }
  if constexpr (detail::des_enum_member_checks_v<Ctx, Type>) {
    detail::check_enum_members(c, *el);
  }
  if constexpr (detail::des_skipped_member_checks<Ctx, Type>()) {
    detail::check_skipped_members(c, *el);
  }
#endif
  // The members have to be converted first, and nothing may change them any
  // more: after a first pass that writes, this has to wait for the second one,
  // unless the blocks are in order.
  if constexpr (detail::has_consistency_check_v<Type> &&
                is_mode_disabled(Ctx::MODE, mode::UNCHECKED)) {
    if (is_mode_enabled(Ctx::MODE, mode::_PHASE_II) || !c.is_modified_) {
      c.require(el->cista_is_consistent(), "inconsistent container");
    } else if (c.is_in_order() && !el->cista_is_consistent()) {
      c.leave_order();  // The second pass decides.
    }
  }
}

// Visits the children of an owner that had to wait. Its own checks are out of
// date if something has been converted since.
template <typename Ctx, typename T>
void detail::deserialize_deferred(Ctx const& c, T* el) {
  if (is_mode_disabled(Ctx::MODE, mode::_PHASE_II) && c.is_modified_) {
    auto const unclaimed = c.unclaimed_;
    c.unclaimed_ = c.buffer_size();
    check_state(c, el);
    c.unclaimed_ = unclaimed;
  }
  detail::deserialize_children(c, el);
}

// --- PAIR<A,B> ---
template <typename Ctx, typename A, typename B, typename Fn>
CISTA_FORCE_INLINE detail::cista_overload<pair<A, B>> recurse(Ctx&,
                                                              pair<A, B>* el,
                                                              Fn&& fn) {
  fn(&el->first);
  fn(&el->second);
  return detail::overload_tag(el);
}

template <typename Ctx, typename A, typename B, typename Fn>
CISTA_FORCE_INLINE detail::cista_overload<std::pair<A, B>> recurse(
    Ctx&, std::pair<A, B>* el, Fn&& fn) {
  fn(&el->first);
  fn(&el->second);
  return detail::overload_tag(el);
}

// --- OFFSET_PTR<T> ---
template <typename Ctx, typename T>
CISTA_FORCE_INLINE detail::cista_overload<offset_ptr<T>> convert_endian_and_ptr(
    Ctx const& c, offset_ptr<T>* el) {
  c.convert_endian(el->offset_);
  return detail::overload_tag(el);
}

template <typename Ctx, typename T>
CISTA_FORCE_INLINE detail::cista_overload<offset_ptr<T>> check_state(
    Ctx const& c, offset_ptr<T>* el) {
  c.check_ptr(*el);
  return detail::overload_tag(el);
}

template <typename Ctx, typename T, typename Fn>
CISTA_FORCE_INLINE detail::cista_overload<offset_ptr<T>> recurse(
    Ctx& c, offset_ptr<T>* el, Fn&& fn) {
  if constexpr (is_mode_enabled(Ctx::MODE,
                                mode::DEEP_CHECK | mode::_PHASE_II)) {
    CISTA_UNUSED_PARAM(fn)
    follow_ptr(c, static_cast<T*>(*el));
  } else {
    CISTA_UNUSED_PARAM(c)
    CISTA_UNUSED_PARAM(el)
    CISTA_UNUSED_PARAM(fn)
  }
  return detail::overload_tag(el);
}

// --- VECTOR<T> ---
namespace detail {
template <typename Ctx, typename T, template <typename> typename Ptr,
          bool Indexed, typename TemplateSizeType, typename Object>
CISTA_FORCE_INLINE void convert_own_fields(
    Ctx const& c, basic_vector<T, Ptr, Indexed, TemplateSizeType>* el,
    Object object) {
  detail::convert_own_ptr(c, &el->el_, object);
  c.convert_endian(el->allocated_size_);
  c.convert_endian(el->used_size_);
}
}  // namespace detail

template <typename Ctx, typename T, template <typename> typename Ptr,
          bool Indexed, typename TemplateSizeType>
CISTA_FORCE_INLINE
    detail::cista_overload<basic_vector<T, Ptr, Indexed, TemplateSizeType>>
    convert_endian_and_ptr(
        Ctx const& c, basic_vector<T, Ptr, Indexed, TemplateSizeType>* el) {
  convert_own_fields(c, el, detail::object_unchecked{});
  return detail::overload_tag(el);
}

template <typename Ctx, typename T, template <typename> typename Ptr,
          bool Indexed, typename TemplateSizeType>
CISTA_FORCE_INLINE
    detail::cista_overload<basic_vector<T, Ptr, Indexed, TemplateSizeType>>
    check_state(Ctx const& c,
                basic_vector<T, Ptr, Indexed, TemplateSizeType>* el) {
  auto const size = checked_multiplication(
      static_cast<std::size_t>(el->allocated_size_), sizeof(T));
  c.check_block(el->el_, size);
  c.check_false(el->self_allocated_, "vec self-allocated");
  c.require(el->allocated_size_ == el->used_size_, "vec size mismatch");
  c.require((el->size() == 0U) == (el->el_ == nullptr), "vec size=0 <=> ptr=0");
  return detail::overload_tag(el);
}

namespace detail {

// True if loading a vector of T tells the processor which elements come next.
//
// Without reflection, every element is visited, although most of its members
// need no work. GCC may arrange this loop so that it waits for each element.
// Smaller ones share their cache lines, and for larger ones the processor sees
// by itself what comes next. Not with raw pointers: then the elements are
// changed, and this takes longer. The same is true for the code of Clang.
template <typename T, typename Ptr>
inline constexpr bool loads_elements_ahead_v =
#if CISTA_HAS_REFLECTION || defined(CISTA_NO_PREFETCH) || \
    !defined(__GNUC__) || defined(__clang__)
    false;
#else
    sizeof(T) >= 64U && sizeof(T) <= 256U && !std::is_pointer_v<Ptr>;
#endif

template <typename T>
CISTA_FORCE_INLINE void prefetch_behind(T const* const el) {
#if defined(__GNUC__)
  // Not a pointer: it can be behind the end of the buffer.
  __builtin_prefetch(reinterpret_cast<void const*>(
      reinterpret_cast<std::uintptr_t>(el) + 512U));
#else
  CISTA_UNUSED_PARAM(el)
#endif
}

}  // namespace detail

template <typename Ctx, typename T, template <typename> typename Ptr,
          bool Indexed, typename TemplateSizeType, typename Fn>
CISTA_FORCE_INLINE
    detail::cista_overload<basic_vector<T, Ptr, Indexed, TemplateSizeType>>
    recurse(Ctx&, basic_vector<T, Ptr, Indexed, TemplateSizeType>* el,
            Fn&& fn) {
  if constexpr (detail::loads_bools_at_once_v<std::decay_t<Fn>, T>) {
    fn.load_bools(ptr_cast(el->el_), static_cast<std::size_t>(el->used_size_));
  } else {
    for (auto& m : *el) {  // NOLINT(clang-analyzer-core.NullDereference)
      if constexpr (detail::loads_elements_ahead_v<T, Ptr<T>>) {
        detail::prefetch_behind(&m);
      }
      fn(&m);
    }
  }
  return detail::overload_tag(el);
}

// --- CSTRING ---
namespace detail {
template <typename Ctx, typename Ptr, typename Object>
CISTA_FORCE_INLINE void convert_own_fields(Ctx const& c,
                                           generic_cstring<Ptr>* el,
                                           Object object) {
  if (!el->is_short()) {
    detail::convert_own_ptr(c, &el->h_.ptr_, object);
    c.convert_endian(el->h_.size_);
  }
}
}  // namespace detail

template <typename Ctx, typename Ptr>
CISTA_FORCE_INLINE detail::cista_overload<generic_cstring<Ptr>>
convert_endian_and_ptr(Ctx const& c, generic_cstring<Ptr>* el) {
  convert_own_fields(c, el, detail::object_unchecked{});
  return detail::overload_tag(el);
}

template <typename Ctx, typename Ptr>
CISTA_FORCE_INLINE detail::cista_overload<generic_cstring<Ptr>> check_state(
    Ctx const& c, generic_cstring<Ptr>* el) {
  if (!el->is_short()) {
    c.require(el->h_.ptr_ != nullptr, "cstring: heap mode needs data");
    // The serializer writes the characters and a terminating zero.
    auto const size = checked_addition(static_cast<std::size_t>(el->h_.size_),
                                       std::size_t{1U});
    c.check_block(el->h_.ptr_, size);
    c.check_false(el->h_.self_allocated_, "cstring self-allocated");
  } else {
    c.require(el->size() <= generic_cstring<Ptr>::short_length_limit,
              "cstring short length");
  }
  if (c.has_failed()) {
    return detail::overload_tag(el);
  }
  c.require(el->data()[el->size()] == '\0', "cstring terminator");
  return detail::overload_tag(el);
}

template <typename Ctx, typename Ptr>
CISTA_FORCE_INLINE detail::cista_overload<basic_cstring<Ptr>>
convert_endian_and_ptr(Ctx const& c, basic_cstring<Ptr>* el) {
  convert_endian_and_ptr(c, static_cast<generic_cstring<Ptr>*>(el));
  return detail::overload_tag(el);
}

template <typename Ctx, typename Ptr>
CISTA_FORCE_INLINE detail::cista_overload<basic_cstring<Ptr>> check_state(
    Ctx const& c, basic_cstring<Ptr>* el) {
  check_state(c, static_cast<generic_cstring<Ptr>*>(el));
  return detail::overload_tag(el);
}

// --- STRING ---
namespace detail {
template <typename Ctx, typename Ptr, typename Object>
CISTA_FORCE_INLINE void convert_own_fields(Ctx const& c,
                                           generic_string<Ptr>* el,
                                           Object object) {
  if (*reinterpret_cast<std::uint8_t const*>(&el->s_.is_short_) == 0U) {
    detail::convert_own_ptr(c, &el->h_.ptr_, object);
    c.convert_endian(el->h_.size_);
  }
}
}  // namespace detail

template <typename Ctx, typename Ptr>
CISTA_FORCE_INLINE detail::cista_overload<generic_string<Ptr>>
convert_endian_and_ptr(Ctx const& c, generic_string<Ptr>* el) {
  convert_own_fields(c, el, detail::object_unchecked{});
  return detail::overload_tag(el);
}

template <typename Ctx, typename Ptr>
CISTA_FORCE_INLINE detail::cista_overload<generic_string<Ptr>> check_state(
    Ctx const& c, generic_string<Ptr>* el) {
  c.check_bool(el->s_.is_short_);
  if (!el->is_short()) {
    auto const size =
        checked_multiplication(static_cast<std::size_t>(el->h_.size_),
                               sizeof(typename generic_string<Ptr>::CharT));
    c.check_block(el->h_.ptr_, size);
    c.check_false(el->h_.self_allocated_, "string self-allocated");
    c.require((el->h_.size_ == 0) == (el->h_.ptr_ == nullptr),
              "str size=0 <=> ptr=0");
  }
  return detail::overload_tag(el);
}

template <typename Ctx, typename Ptr, typename Fn>
CISTA_FORCE_INLINE detail::cista_overload<generic_string<Ptr>> recurse(
    Ctx&, generic_string<Ptr>* el, Fn&& fn) {
  using Type = generic_string<Ptr>;
  if constexpr (sizeof(typename Type::CharT) > 1) {
    typename Type::CharT* s = el->data();
    std::size_t const size = static_cast<std::size_t>(el->size());
    for (std::size_t i = 0; i < size; ++i) {
      fn(&s[i]);
    }
  }
  return detail::overload_tag(el);
}

template <typename Ctx, typename Ptr>
CISTA_FORCE_INLINE detail::cista_overload<basic_string<Ptr>>
convert_endian_and_ptr(Ctx const& c, basic_string<Ptr>* el) {
  convert_endian_and_ptr(c, static_cast<generic_string<Ptr>*>(el));
  return detail::overload_tag(el);
}

template <typename Ctx, typename Ptr>
CISTA_FORCE_INLINE detail::cista_overload<basic_string<Ptr>> check_state(
    Ctx const& c, basic_string<Ptr>* el) {
  check_state(c, static_cast<generic_string<Ptr>*>(el));
  return detail::overload_tag(el);
}

template <typename Ctx, typename Ptr, typename Fn>
CISTA_FORCE_INLINE detail::cista_overload<basic_string<Ptr>> recurse(
    Ctx& c, basic_string<Ptr>* el, Fn&& fn) {
  recurse(c, static_cast<generic_string<Ptr>*>(el), fn);
  return detail::overload_tag(el);
}

template <typename Ctx, typename Ptr>
CISTA_FORCE_INLINE detail::cista_overload<basic_string_view<Ptr>>
convert_endian_and_ptr(Ctx const& c, basic_string_view<Ptr>* el) {
  convert_endian_and_ptr(c, static_cast<generic_string<Ptr>*>(el));
  return detail::overload_tag(el);
}

template <typename Ctx, typename Ptr>
CISTA_FORCE_INLINE detail::cista_overload<basic_string_view<Ptr>> check_state(
    Ctx const& c, basic_string_view<Ptr>* el) {
  check_state(c, static_cast<generic_string<Ptr>*>(el));
  return detail::overload_tag(el);
}

template <typename Ctx, typename Ptr, typename Fn>
CISTA_FORCE_INLINE detail::cista_overload<basic_string_view<Ptr>> recurse(
    Ctx& c, basic_string_view<Ptr>* el, Fn&& fn) {
  recurse(c, static_cast<generic_string<Ptr>*>(el), fn);
  return detail::overload_tag(el);
}

// --- UNIQUE_PTR<T> ---
namespace detail {
template <typename Ctx, typename T, typename Ptr, typename Object>
CISTA_FORCE_INLINE void convert_own_fields(Ctx const& c,
                                           basic_unique_ptr<T, Ptr>* el,
                                           Object object) {
  detail::convert_own_ptr(c, &el->el_, object);
}
}  // namespace detail

template <typename Ctx, typename T, typename Ptr>
CISTA_FORCE_INLINE detail::cista_overload<basic_unique_ptr<T, Ptr>>
convert_endian_and_ptr(Ctx const& c, basic_unique_ptr<T, Ptr>* el) {
  convert_own_fields(c, el, detail::object_unchecked{});
  return detail::overload_tag(el);
}

template <typename Ctx, typename T, typename Ptr>
CISTA_FORCE_INLINE detail::cista_overload<basic_unique_ptr<T, Ptr>> check_state(
    Ctx const& c, basic_unique_ptr<T, Ptr>* el) {
  c.check_block(el->el_, el->el_ == nullptr ? 0U : sizeof(T));
  c.check_false(el->self_allocated_, "unique_ptr self-allocated");
  return detail::overload_tag(el);
}

template <typename Ctx, typename T, typename Ptr, typename Fn>
CISTA_FORCE_INLINE detail::cista_overload<basic_unique_ptr<T, Ptr>> recurse(
    Ctx&, basic_unique_ptr<T, Ptr>* el, Fn&& fn) {
  if (el->el_ != nullptr) {
    fn(static_cast<T*>(el->el_));
  }
  return detail::overload_tag(el);
}

// --- MUTABLE_FWS_MULTIMAP<T> ---
template <typename Ctx, typename T, typename SizeType,
          template <typename> typename Vec, std::size_t Log2MaxEntriesPerBucket,
          typename Fn>
CISTA_FORCE_INLINE detail::cista_overload<
    dynamic_fws_multimap_base<T, SizeType, Vec, Log2MaxEntriesPerBucket>>
recurse(
    Ctx&,
    dynamic_fws_multimap_base<T, SizeType, Vec, Log2MaxEntriesPerBucket>* el,
    Fn&& fn) {
  fn(&el->index_);
  fn(&el->data_);
  fn(&el->free_buckets_);
  fn(&el->element_count_);
  return detail::overload_tag(el);
}

// --- HASH_STORAGE<T> ---
namespace detail {
template <typename Ctx, typename T, template <typename> typename Ptr,
          typename GetKey, typename GetValue, typename Hash, typename Eq,
          typename Object>
CISTA_FORCE_INLINE void convert_own_fields(
    Ctx const& c, hash_storage<T, Ptr, GetKey, GetValue, Hash, Eq>* el,
    Object object) {
  detail::convert_own_ptr(c, &el->entries_, object);
  detail::convert_own_ptr(c, &el->ctrl_, object);
  c.convert_endian(el->size_);
  c.convert_endian(el->capacity_);
  c.convert_endian(el->growth_left_);
}
}  // namespace detail

template <typename Ctx, typename T, template <typename> typename Ptr,
          typename GetKey, typename GetValue, typename Hash, typename Eq>
CISTA_FORCE_INLINE
    detail::cista_overload<hash_storage<T, Ptr, GetKey, GetValue, Hash, Eq>>
    convert_endian_and_ptr(
        Ctx const& c, hash_storage<T, Ptr, GetKey, GetValue, Hash, Eq>* el) {
  convert_own_fields(c, el, detail::object_unchecked{});
  return detail::overload_tag(el);
}

template <typename Ctx, typename T, template <typename> typename Ptr,
          typename GetKey, typename GetValue, typename Hash, typename Eq>
CISTA_FORCE_INLINE
    detail::cista_overload<hash_storage<T, Ptr, GetKey, GetValue, Hash, Eq>>
    check_state(Ctx const& c,
                hash_storage<T, Ptr, GetKey, GetValue, Hash, Eq>* el) {
  using Type = decay_t<remove_pointer_t<decltype(el)>>;
  c.require(el->ctrl_ != nullptr, "hash storage: ctrl must be set");

  // The capacity has 64 bits on every platform. Do not let it wrap around to
  // a small one where std::size_t has 32 bits.
  auto const capacity = static_cast<std::size_t>(el->capacity_);
  c.require(capacity == el->capacity_, "hash storage: capacity out of bounds");
  c.require((el->capacity_ & (el->capacity_ + 1U)) == 0U,
            "hash storage: capacity must be 2^n-1");
  auto const entries_size = checked_multiplication(capacity, sizeof(T));
  auto const ctrl_size =
      checked_addition(capacity, 1U, static_cast<std::size_t>(Type::WIDTH));
  auto const size = checked_addition(entries_size, ctrl_size);
  if (el->entries_ != nullptr) {
    c.check_block(el->entries_, size);
    c.check_ptr(el->ctrl_, ctrl_size);
  } else {
    // An empty table has a block for its control bytes: serialize() writes 16,
    // and the table uses 1 + WIDTH of them.
    c.check_block(el->ctrl_, ctrl_size);
    c.expect_gap(15U - Type::WIDTH);
    c.claim(entries_size);
  }
  if (c.has_failed()) {
    return detail::overload_tag(el);
  }
  c.require(
      el->entries_ == nullptr ||
          reinterpret_cast<std::uint8_t const*>(ptr_cast(el->ctrl_)) ==
              reinterpret_cast<std::uint8_t const*>(ptr_cast(el->entries_)) +
                  entries_size,
      "hash storage: entries!=null -> ctrl = entries+capacity");
  c.require(
      (el->entries_ == nullptr) == (el->capacity_ == 0U && el->size_ == 0U),
      "hash storage: entries=null <=> size=capacity=0");

  c.check_false(el->self_allocated_, "hash storage: self-allocated");

  using st_t = typename Type::size_type;
  auto total_empty = st_t{0U}, total_full = st_t{0U}, total_deleted = st_t{0U};
  if (auto const n = detail::count_ctrl_bytes(ptr_cast(el->ctrl_), capacity);
      n.valid_) {
    total_empty = n.empty_;
    total_full = n.full_;
    total_deleted = el->capacity_ - total_empty - total_full;
  } else {
    // A small table, or there is an error: look at every byte.
    c.require(el->ctrl_[el->capacity_] == Type::END,
              "hash storage: end ctrl byte");
    c.require(
        std::all_of(ptr_cast(el->ctrl_),
                    ptr_cast(el->ctrl_) + el->capacity_ + 1U + Type::WIDTH,
                    [](typename Type::ctrl_t const ctrl) {
                      return Type::is_empty(ctrl) || Type::is_deleted(ctrl) ||
                             Type::is_full(ctrl) || ctrl == Type::ctrl_t::END;
                    }),
        "hash storage: ctrl bytes must be empty or deleted or full");

    for (auto i = st_t{0U}; i != Type::WIDTH; ++i) {
      c.require(el->ctrl_[el->capacity_ + 1U + i] ==
                    (i < el->capacity_ ? el->ctrl_[i] : Type::EMPTY),
                "hash storage: cloned ctrl bytes");
    }

    for (auto i = st_t{0U}; i != el->capacity_; ++i) {
      auto const ctrl = el->ctrl_[i];
      total_empty += Type::is_empty(ctrl) ? 1U : 0U;
      total_full += Type::is_full(ctrl) ? 1U : 0U;
      total_deleted += Type::is_deleted(ctrl) ? 1U : 0U;
    }
  }

  c.require(el->size_ == total_full, "hash storage: size");
  c.require(total_empty + total_full + total_deleted == el->capacity_,
            "hash storage: empty + full + deleted = capacity");

  // Full and deleted slots both count towards the maximum load.
  auto const max_load = Type::capacity_to_growth(el->capacity_);
  auto const load = total_full + total_deleted;
  c.require(load <= max_load && el->growth_left_ <= max_load - load,
            "hash storage: growth left");
  return detail::overload_tag(el);
}

template <typename Ctx, typename T, template <typename> typename Ptr,
          typename GetKey, typename GetValue, typename Hash, typename Eq,
          typename Fn>
CISTA_FORCE_INLINE
    detail::cista_overload<hash_storage<T, Ptr, GetKey, GetValue, Hash, Eq>>
    recurse(Ctx&, hash_storage<T, Ptr, GetKey, GetValue, Hash, Eq>* el,
            Fn&& fn) {
  // Not with the iterators of the table: they follow the control bytes, which
  // an entry of a crafted buffer could change.
  auto* const entries = ptr_cast(el->entries_);
  detail::for_each_full<!detail::is_predicting_v<Ctx>>(
      ptr_cast(el->ctrl_), static_cast<std::size_t>(el->capacity_),
      [&](std::size_t const i) {
        if constexpr (detail::is_predicting_v<Ctx>) {
          return fn(entries + i);
        } else {
          fn(entries + i);
        }
      });
  return detail::overload_tag(el);
}

// --- BITVEC ---
template <typename Ctx, typename Vec, typename Key>
CISTA_FORCE_INLINE detail::cista_overload<basic_bitvec<Vec, Key>>
convert_endian_and_ptr(Ctx const& c, basic_bitvec<Vec, Key>* el) {
  c.convert_endian(el->size_);
  return detail::overload_tag(el);
}

// --- BITSET<SIZE> ---
template <typename Ctx, std::size_t Size, typename Fn>
CISTA_FORCE_INLINE detail::cista_overload<bitset<Size>> recurse(
    Ctx&, bitset<Size>* el, Fn&& fn) {
  fn(&el->blocks_);
  return detail::overload_tag(el);
}

// --- ARRAY<T> ---
template <typename Ctx, typename T, std::size_t Size, typename Fn>
CISTA_FORCE_INLINE detail::cista_overload<array<T, Size>> recurse(
    Ctx&, array<T, Size>* el, Fn&& fn) {
  for (auto& m : *el) {
    fn(&m);
  }
  return detail::overload_tag(el);
}

// --- VARIANT<T...> ---
template <typename Ctx, typename... T>
CISTA_FORCE_INLINE detail::cista_overload<variant<T...>> convert_endian_and_ptr(
    Ctx const& c, variant<T...>* el) {
  c.convert_endian(el->idx_);
  return detail::overload_tag(el);
}

template <typename Ctx, typename Fn, typename... T>
CISTA_FORCE_INLINE detail::cista_overload<variant<T...>> recurse(
    Ctx&, variant<T...>* el, Fn&& fn) {
  el->apply([&](auto&& t) { fn(&t); });
  return detail::overload_tag(el);
}

template <typename Ctx, typename... T>
CISTA_FORCE_INLINE detail::cista_overload<variant<T...>> check_state(
    Ctx const& c, variant<T...>* el) {
  c.require(el->index() < sizeof...(T), "variant index");
  return detail::overload_tag(el);
}

// --- OPTIONAL<T> ---
template <typename Ctx, typename T>
CISTA_FORCE_INLINE detail::cista_overload<optional<T>> check_state(
    Ctx const& c, optional<T>* el) {
  c.check_bool(el->valid_);
  return detail::overload_tag(el);
}

template <typename Ctx, typename Fn, typename T>
CISTA_FORCE_INLINE detail::cista_overload<optional<T>> recurse(Ctx&,
                                                               optional<T>* el,
                                                               Fn&& fn) {
  if (el->valid_) {
    fn(&(el->value()));
  }
  return detail::overload_tag(el);
}

// --- TUPLE<T...> ---
template <typename Ctx, typename Fn, typename... T>
CISTA_FORCE_INLINE detail::cista_overload<tuple<T...>> recurse(Ctx&,
                                                               tuple<T...>* el,
                                                               Fn&& fn) {
  cista::apply([&](auto&&... args) { (fn(&args), ...); }, *el);
  return detail::overload_tag(el);
}

// --- TIMEPOINT ---
template <typename Ctx, typename Clock, typename Dur>
CISTA_FORCE_INLINE detail::cista_overload<std::chrono::time_point<Clock, Dur>>
convert_endian_and_ptr(Ctx const& c, std::chrono::time_point<Clock, Dur>* el) {
  c.convert_endian(*reinterpret_cast<typename Dur::rep*>(el));
  return detail::overload_tag(el);
}

// --- DURATION ---
template <typename Ctx, typename Rep, typename Period>
CISTA_FORCE_INLINE detail::cista_overload<std::chrono::duration<Rep, Period>>
convert_endian_and_ptr(Ctx const& c, std::chrono::duration<Rep, Period>* el) {
  c.convert_endian(*reinterpret_cast<Rep*>(el));
  return detail::overload_tag(el);
}

// --- COMPLEX<T> ---
template <typename Ctx, typename T, typename Fn>
CISTA_FORCE_INLINE detail::cista_overload<std::complex<T>> recurse(
    Ctx&, std::complex<T>* el, Fn&& fn) {
  auto* const parts = reinterpret_cast<T*>(el);
  fn(&parts[0]);
  fn(&parts[1]);
  return detail::overload_tag(el);
}

namespace detail {

template <typename Ctx, typename Tasks>
void run_tasks(Ctx const& c, Tasks& tasks) {
  while (!tasks.empty()) {
    auto const t = tasks.back();
    tasks.pop_back();
    c.depth_ = 0U;
    t.fn_(&c, t.el_);
    if (&tasks != &c.tasks_) {
      run_tasks(c, c.tasks_);
    }
  }
}

#if CISTA_HAS_REFLECTION

// ---- Loading data that are where serialize() puts them: the same steps as
// deserialize_checked() and deserialize_children() for a predicting_context,
// but these functions return false if something is not as predicted. That is
// [[unlikely]] everywhere: GCC then keeps the code for the usual case together.
template <mode Mode, typename T>
CISTA_FORCE_INLINE bool is_as_predicted(predicting_context<Mode> const& c,
                                        T* el);

// The same as a function that the compiler does not have to inline.
template <mode Mode, typename T>
bool is_as_predicted_out_of_line(predicting_context<Mode> const& c, T* el) {
  return is_as_predicted(c, el);
}

template <mode Mode, typename T>
CISTA_FORCE_INLINE bool are_children_as_predicted(
    predicting_context<Mode> const& c, T* el) {
  using Ctx = deserialization_context<Mode>;
  if constexpr (is_generic_recurse_v<Ctx, T> && !is_indexed_v<T> &&
                is_reflected_aggregate_v<T>) {
    template for (constexpr auto m : fields_v<T>) {
      using Member = field_type_t<m>;
      if constexpr (!des_verbatim_v<Ctx, Member>) {
        if constexpr (is_wide_v<T> && std::is_class_v<Member>) {
          if (!is_as_predicted_out_of_line(c, &(el->[:m:]))) [[unlikely]] {
            return false;
          }
        } else {
          if (!is_as_predicted(c, &(el->[:m:]))) [[unlikely]] {
            return false;
          }
        }
      }
    }
    return true;
  } else if constexpr (is_vector_v<T>) {
    if constexpr (loads_bools_at_once_v<child_loader<Ctx, T>,
                                        typename T::value_type>) {
      return are_valid_bools(ptr_cast(el->el_),
                             static_cast<std::size_t>(el->used_size_));
    } else {
      for (auto& x : *el) {
        if (!is_as_predicted(c, &x)) [[unlikely]] {
          return false;
        }
      }
      return true;
    }
  } else {
    // A hash table stops at the first entry that is not as predicted. The other
    // types call this for all children.
    auto r = true;
    recurse(c, el, [&](auto* child) CISTA_LAMBDA_INLINE {
      if constexpr (!des_verbatim_v<Ctx,
                                    std::remove_pointer_t<decltype(child)>>) {
        if constexpr (!des_children_checked_v<Ctx, T>) {
          c.check_ptr(child);
        }
        r = r && !c.has_failed() && is_as_predicted(c, child);
      }
      return r;
    });
    return r;
  }
}

// The children of a container that can contain itself. See
// deserialize_elements_of().
template <mode Mode, typename T>
inline bool are_elements_as_predicted(predicting_context<Mode> const& c,
                                      T* el) {
  auto const copy = c;  // The compiler can keep a copy in registers.
  ++copy.depth_;
  // At this depth, deserialize_checked() changes the order.
  auto const r = copy.depth_ <= deserialization_context<Mode>::kMaxDepth &&
                 are_children_as_predicted(copy, el);
  c.next_ = copy.next_;
  return r;
}

template <mode Mode, typename T>
CISTA_FORCE_INLINE bool is_as_predicted(predicting_context<Mode> const& c,
                                        T* el) {
  using Ctx = deserialization_context<Mode>;
  using Type = decay_t<T>;
  if constexpr (des_verbatim_v<Ctx, Type>) {
    return true;
  } else if constexpr (std::is_array_v<Type>) {
    for (auto& entry : *el) {
      if (!is_as_predicted(c, &entry)) [[unlikely]] {
        return false;
      }
    }
    return true;
  } else {
    if constexpr (picked_check_state_v<Ctx, Type> == picked::container &&
                  requires { has_predicted_state(c, el); }) {
      if (!has_predicted_state(c, el)) [[unlikely]] {
        return false;
      }
    } else {
      check_state(c, el);
    }
    if constexpr (des_enum_type_checks_v<Ctx, Type>) {
      using value_t = enum_value<Type>;
      check_enum<enum_type_checks_v<typename value_t::type>>(c,
                                                             value_t::get(*el));
    }
    if (c.has_failed()) [[unlikely]] {
      return false;
    }
    if constexpr (skips_children<Ctx, Type>()) {
      // Nothing to do.
    } else if constexpr (can_contain_itself<Type>::value) {
      if (!are_elements_as_predicted(c, el)) [[unlikely]] {
        return false;
      }
    } else {
      if (!are_children_as_predicted(c, el)) [[unlikely]] {
        return false;
      }
    }
    if constexpr (des_enum_member_checks_v<Ctx, Type>) {
      check_enum_members(c, *el);
    }
    if constexpr (des_skipped_member_checks<Ctx, Type>()) {
      check_skipped_members(c, *el);
    }
    if constexpr (has_consistency_check_v<Type>) {
      if (!c.has_failed()) {
        c.require(el->cista_is_consistent(), "inconsistent container");
      }
    }
    return !c.has_failed();
  }
}

template <mode Mode, typename T>
bool is_root_as_predicted(std::uint8_t const* from, std::uint8_t const* to,
                          T* el) {
  auto const c = predicting_context<Mode>{from, to, el};
  c.check_ptr(el);
  return !c.has_failed() && is_as_predicted(c, el);
}

#endif

template <typename Ctx, typename T>
void deserialize_all(Ctx const& c, T* el) {
  deserialize(c, el);
  // Most data has no tasks: with this check, the compiler leaves run_tasks()
  // out of the functions that load.
  if constexpr (is_mode_disabled(Ctx::MODE, mode::UNCHECKED)) {
    if (!c.tasks_.empty()) {
      run_tasks(c, c.tasks_);
    }
  }
  if constexpr (is_mode_enabled(Ctx::MODE,
                                mode::DEEP_CHECK | mode::_PHASE_II)) {
    c.is_following_ptrs_ = true;
    c.unclaimed_ = c.buffer_size();
    if (!c.ptrs_.empty()) {
      run_tasks(c, c.ptrs_);
    }
  }
}

// The second pass. Most buffers do not need it: it must not slow down the first
// one.
template <typename Ctx, typename T>
CISTA_NEVER_INLINE void deserialize_again(std::uint8_t const* from,
                                          std::uint8_t const* to, T* el) {
  auto const c = Ctx{from, to};
  deserialize_all(c, el);
}

// Loads the root object with the usual checks.
template <mode Mode, typename T>
CISTA_FORCE_INLINE void deserialize_root(std::uint8_t const* from,
                                         std::uint8_t const* to, T* el) {
  using deep_context = deep_check_context<Mode | mode::_PHASE_II>;

  // Also without DEEP_CHECK, there is a second pass if the first one has
  // converted something: that can change what it has already checked, unless
  // the blocks are in order.
  if constexpr (can_follow_order_v<deserialization_context<Mode>, deep_context,
                                   decay_t<T>>) {
    ordered_context<Mode> c{from, to, el};
    deserialize_all(c, el);
    if (c.is_modified_ && !c.is_in_order()) {
      deserialize_again<deep_context>(from, to, el);
    }
  } else {
    deserialization_context<Mode> c{from, to};
    c.check_ptr(el);
    deserialize_all(c, el);
    if constexpr ((is_mode_enabled(Mode, mode::DEEP_CHECK) ||
                   is_mode_disabled(Mode, mode::UNCHECKED)) &&
                  needs_second_pass_v<deep_context, decay_t<T>>) {
      if (is_mode_enabled(Mode, mode::DEEP_CHECK) || c.is_modified_) {
        deserialize_again<deep_context>(from, to, el);
      }
    }
  }
}

#if CISTA_HAS_REFLECTION

// The same for data that are not as predicted. Inlined, it would slow down all
// other loads: small ones take only a few nanoseconds, and would have to set up
// its stack frame. It returns el, so that deserialize() can jump to it.
template <mode Mode, typename T>
CISTA_NEVER_INLINE T* deserialize_unpredicted(std::uint8_t const* from,
                                              std::uint8_t const* to, T* el) {
  deserialize_root<Mode>(from, to, el);
  return el;
}

#endif

}  // namespace detail

template <typename T, mode const Mode = mode::NONE>
T* deserialize(std::uint8_t* from, std::uint8_t* to = nullptr) {
  if constexpr (is_mode_enabled(Mode, mode::CAST)) {
    CISTA_UNUSED_PARAM(to)
    return reinterpret_cast<T*>(from);
  } else {
    check<T, Mode>(from, to);
    auto const el = reinterpret_cast<T*>(from + root_start<T>(Mode));

#if CISTA_HAS_REFLECTION
    if constexpr (detail::can_predict_v<
                      deserialization_context<Mode>,
                      deep_check_context<Mode | mode::_PHASE_II>, decay_t<T>>) {
      if (!detail::is_root_as_predicted<Mode>(from, to, el)) {
        return detail::deserialize_unpredicted<Mode>(from, to, el);
      }
    } else
#endif
    {
      detail::deserialize_root<Mode>(from, to, el);
    }

    return el;
  }
}

template <typename T, mode const Mode = mode::NONE>
T const* deserialize(std::uint8_t const* from,
                     std::uint8_t const* to = nullptr) {
  static_assert(!endian_conversion_necessary<Mode>(), "cannot be const");
  return deserialize<T, Mode | mode::_CONST>(const_cast<std::uint8_t*>(from),
                                             const_cast<std::uint8_t*>(to));
}

template <typename T, mode const Mode = mode::NONE, typename CharT>
T const* deserialize(CharT const* from, CharT const* to = nullptr) {
  static_assert(sizeof(CharT) == 1U, "byte size entries");
  return deserialize<T, Mode>(reinterpret_cast<std::uint8_t const*>(from),
                              reinterpret_cast<std::uint8_t const*>(to));
}

template <typename T, mode const Mode = mode::NONE, typename CharT>
T* deserialize(CharT* from, CharT* to = nullptr) {
  static_assert(sizeof(CharT) == 1U, "byte size entries");
  return deserialize<T, Mode>(reinterpret_cast<std::uint8_t*>(from),
                              reinterpret_cast<std::uint8_t*>(to));
}

template <typename T, mode const Mode = mode::NONE>
T const* deserialize(std::string_view c) {
  return deserialize<T, Mode>(c.data(), c.data() + c.size());
}

template <typename T, mode const Mode = mode::NONE, typename Container>
auto deserialize(Container& c) {
  verify(c.size() >= sizeof(T), "invalid range");
  return deserialize<T, Mode>(&c[0], &c[0] + c.size());
}

template <typename T, mode const Mode = mode::NONE>
T* unchecked_deserialize(std::uint8_t* from, std::uint8_t* to = nullptr) {
  return deserialize<T, Mode | mode::UNCHECKED>(from, to);
}

template <typename T, mode const Mode = mode::NONE, typename Container>
T* unchecked_deserialize(Container& c) {
  verify(c.size() >= sizeof(T), "invalid range");
  return unchecked_deserialize<T, Mode>(&c[0], &c[0] + c.size());
}

template <typename T, mode const Mode = mode::NONE>
T copy_from_potentially_unaligned(std::string_view buf) {
  struct aligned {
    explicit aligned(std::string_view buf)
        : mem_{static_cast<std::uint8_t*>(
              CISTA_ALIGNED_ALLOC(sizeof(max_align_t), buf.size()))} {
      verify(mem_ != nullptr, "failed to allocate aligned memory");
      std::memcpy(mem_, buf.data(), buf.size());
    }
    ~aligned() { CISTA_ALIGNED_FREE(sizeof(max_align_t), mem_); }
    std::uint8_t* mem_;
  };

  auto const is_already_aligned =
      (reinterpret_cast<std::uintptr_t>(buf.data()) % sizeof(max_align_t)) ==
      0U;
  if (is_already_aligned) {
    return *deserialize<T, Mode>(buf);
  }
  auto copy = aligned{buf};
  return *deserialize<T, Mode>(copy.mem_, copy.mem_ + buf.size());
}

namespace raw {
using cista::deserialize;
using cista::unchecked_deserialize;
}  // namespace raw

namespace offset {
using cista::deserialize;
using cista::unchecked_deserialize;
}  // namespace offset

}  // namespace cista
