#pragma once

// Which objects has DEEP_CHECK already visited?
//
// It follows a pointer only if nobody has visited its target yet. Otherwise, a
// ring of pointers would never end.

#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <set>
#include <type_traits>
#include <utility>
#include <vector>

#include "cista/attributes.h"

namespace cista::detail {

// Its address identifies T. (Not const: linkers can merge equal constants.)
template <typename T>
inline char type_id_v{};

// Remembers pairs of a type and an address: a struct and its first member have
// the same address.
//
// A type with many objects in the buffer gets one bit for each aligned address,
// which is much faster than a std::set. But the memory for the bits has to be
// cleared first, which takes long for a large buffer with few pointers. So the
// first objects of every type go to the set.
//
// (Not a hash table: whoever makes a buffer could choose addresses that
// collide.)
//
// CISTA_NO_VISITED_BITS: everything goes to the set.
struct visited_objects {
  // The size is 0 if nobody knows where the buffer ends.
  visited_objects(std::intptr_t const from, std::size_t const size)
      : from_{static_cast<std::uintptr_t>(from)}, size_{size} {}

  // Returns false if the object has been added before. For a pointer type, it
  // is the alignment of the target that counts.
  template <typename Type>
  CISTA_NEVER_INLINE bool add(void const* ptr) {
    auto const address = reinterpret_cast<std::uintptr_t>(ptr);
    if (set_.size() < kFewObjects) {
      return set_.emplace(&type_id_v<Type>, address).second;
    }
    return add_to_many<std::alignment_of_v<std::remove_pointer_t<Type>>>(
        &type_id_v<Type>, address);
  }

private:
  using word_t = std::uint64_t;
  static constexpr auto const kBitsPerWord = std::size_t{64U};

  // Up to here, it is not worth counting the objects of each type.
#if defined(CISTA_NO_VISITED_BITS)
  static constexpr auto const kFewObjects =
      std::numeric_limits<std::size_t>::max();
#else
  static constexpr auto const kFewObjects = std::size_t{32U};
#endif

  // Clearing this many words takes about as long as adding an object to the
  // set.
  static constexpr auto const kWordsPerObject = std::size_t{128U};

  struct objects_of_type {
    std::size_t n_in_set_{0U};
    std::vector<word_t> bits_;
  };

  template <std::size_t Alignment>
  bool add_to_many(void const* const type, std::uintptr_t const address) {
    // With UNCHECKED, or if a function of the user follows a pointer, an object
    // can be anywhere.
    if (!has_bit<Alignment>(address)) {
      return set_.emplace(type, address).second;
    }
    auto& objects = types_[type];
    if (objects.bits_.empty()) {
      auto const n_words = (size_ - 1U) / Alignment / kBitsPerWord + 1U;
      if (objects.n_in_set_ < n_words / kWordsPerObject) {
        ++objects.n_in_set_;
        return set_.emplace(type, address).second;
      }
      start_using_bits<Alignment>(objects, type, n_words);
    }
    return set_bit(objects.bits_, (address - from_) / Alignment);
  }

  template <std::size_t Alignment>
  void start_using_bits(objects_of_type& objects, void const* const type,
                        std::size_t const n_words) const {
    objects.bits_.resize(n_words);
    for (auto it = set_.lower_bound({type, 0U});
         it != end(set_) && it->first == type; ++it) {
      if (has_bit<Alignment>(it->second)) {
        set_bit(objects.bits_, (it->second - from_) / Alignment);
      }
    }
  }

  template <std::size_t Alignment>
  bool has_bit(std::uintptr_t const address) const noexcept {
    return address - from_ < size_ && address % Alignment == 0U;
  }

  static bool set_bit(std::vector<word_t>& bits, std::size_t const i) noexcept {
    auto& word = bits[i / kBitsPerWord];
    auto const bit = word_t{1U} << (i % kBitsPerWord);
    auto const is_new = (word & bit) == 0U;
    word |= bit;
    return is_new;
  }

  std::uintptr_t from_;
  std::size_t size_;
  std::set<std::pair<void const*, std::uintptr_t>> set_;
  std::map<void const*, objects_of_type> types_;
};

}  // namespace cista::detail
