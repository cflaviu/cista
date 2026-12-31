#pragma once

// What deserialize() may leave out for a type, decided at compile time.
// Without reflection every question gets the answer that is always safe.

#include <cstddef>
#include <limits>
#include <type_traits>
#include <utility>

#include "cista/engine/container_model.h"
#include "cista/engine/overload_query.h"
#include "cista/engine/save_analysis.h"
#include "cista/indexed.h"
#include "cista/mode.h"
#include "cista/reflection/backend.h"
#include "cista/reflection/for_each_field.h"
#include "cista/reflection/schema.h"
#include "cista/strong.h"

namespace cista::detail {

// Stands for "the struct that the child is a member of".
using member_of_struct = char[1];

// Tags for convert_own_fields: is the container known to be in the buffer?
struct object_checked {};
struct object_unchecked {};

#if CISTA_HAS_REFLECTION

template <typename Ctx, typename T>
inline constexpr bool is_generic_recurse_v =
    picked_recurse_v<Ctx, T> == picked::generic;

// All four overloadable entry points of loading must be the generic ones.
// If one of them were missed, a function of the user would be skipped.
template <typename Ctx, typename T>
inline constexpr bool is_generic_deserialize_v =
    picked_convert_v<Ctx, T> == picked::generic &&
    picked_check_state_v<Ctx, T> == picked::generic &&
    picked_deserialize_v<Ctx, T> == picked::generic &&
    is_generic_recurse_v<Ctx, T>;

// True if only Cista's own functions (generic or for a container) load a T.
template <typename Ctx, typename T>
inline constexpr bool is_known_deserialize_v =
    picked_convert_v<Ctx, T> != picked::user &&
    picked_check_state_v<Ctx, T> != picked::user &&
    picked_deserialize_v<Ctx, T> != picked::user &&
    picked_recurse_v<Ctx, T> != picked::user;

template <typename Ctx, typename T>
consteval bool des_verbatim();

// Verbatim when loading: deserializing a T that lies inside an
// already checked parent needs no work: nothing to convert, nothing to check,
// nothing to visit.
template <typename Ctx, typename T>
inline constexpr bool des_verbatim_v =
#if defined(CISTA_NO_VERBATIM)
    false;
#else
    des_verbatim<Ctx, std::remove_cv_t<T>>();
#endif

template <typename Ctx, typename... Ts>
consteval bool all_des_verbatim(type_list<Ts...>) {
  return (des_verbatim_v<Ctx, Ts> && ...);
}

// Cista's own overloads that do nothing but visit their parts. Not the ones
// with a tag: loading has to check it.
template <typename Ctx, typename T>
consteval bool des_container_verbatim() {
  using model = container_model<T>;
  if constexpr (model::storage == storage_kind::object) {
    return all_words_verbatim<Ctx>(typename model::words{}) &&
           all_des_verbatim<Ctx>(typename model::children{});
  } else {
    return false;
  }
}

// True if Cista's own functions load T, and so check the memory of everything
// that its recurse visits.
template <typename Ctx, typename T>
inline constexpr bool checks_children_v = is_known_deserialize_v<Ctx, T>;

template <typename Ctx, typename T>
inline constexpr bool has_user_load_hooks_v = !checks_children_v<Ctx, T>;

// True if the children of the container T need no visit: its own hooks have
// converted and checked everything else, including the memory of the children.
// A user overload of check_state may not check that memory: then every child is
// visited.
template <typename Ctx, typename T>
consteval bool des_skip_children() {
  using model = container_model<T>;
  if constexpr (model::storage == storage_kind::other) {
    return false;
  } else if constexpr (all_des_verbatim<Ctx>(typename model::children{})) {
    return checks_children_v<Ctx, T>;
  } else {
    return false;
  }
}

// [[=cista::attr::strict_enum]], strict_flags and skip: values are checked in
// every pass, because the first one can change them (see
// conversions_may_overwrite).
template <typename Ctx>
inline constexpr bool checks_values_v =
    is_mode_disabled(Ctx::MODE, mode::UNCHECKED);

// The enum behind T: T itself or the value type of a strong<T, Tag>.
template <typename T>
struct enum_value {
  using type = T;
  static T const& get(T const& x) { return x; }
};
template <typename T, typename Tag>
struct enum_value<strong<T, Tag>> {
  using type = typename enum_value<T>::type;
  static type const& get(strong<T, Tag> const& x) {
    return enum_value<T>::get(x.v_);
  }
};

// The annotations on the enum type T (or strong<T, Tag>) ask for checks.
template <typename Ctx, typename T>
inline constexpr bool des_enum_type_checks_v =
    checks_values_v<Ctx> &&
    enum_type_checks_v<typename enum_value<T>::type>.any();

template <typename Ctx, typename T>
consteval bool des_enum_member_checks() {
  if constexpr (checks_values_v<Ctx>) {
    return has_enum_member_checks<T>();
  } else {
    return false;
  }
}

// Skipped members are written as zero. Nobody else looks at them, so whoever
// reads one has to be sure that it still is.
template <typename Ctx, typename T>
consteval bool des_skipped_member_checks() {
  if constexpr (checks_values_v<Ctx> && is_reflected_aggregate_v<T>) {
    return skipped_fields_v<T>.size() != 0U;
  } else {
    return false;
  }
}

// A variable template, so that it is computed once per type.
template <typename Ctx, typename T>
inline constexpr bool des_enum_member_checks_v =
    des_enum_member_checks<Ctx, T>();

// True if deserialize(c, el) picks the generic function.
template <typename Ctx, typename T>
inline constexpr bool calls_generic_deserialize_v =
    picked_deserialize_v<Ctx, T> == picked::generic;

// The message for a T that cannot be loaded, see check_can_be_loaded. It names
// the path from T, not from the root.
template <typename Ctx, typename T>
inline constexpr std::string_view loader_error_v = unreadable_type_error(
    ^^is_known_deserialize_v, ^^Ctx, ^^T,
    "cannot be loaded; implement cista_members() or deserialize() for it, mark "
    "it [[=cista::attr::reflect]], or implement an empty check_state() if "
    "loading has nothing to do");

// See ser_bypassed_base_error_v.
template <typename Ctx, typename T>
inline constexpr std::string_view des_bypassed_base_error_v =
    bypassed_base_error(^^is_generic_deserialize_v, ^^is_known_deserialize_v,
                        ^^Ctx, ^^T);

template <typename Ctx, typename T>
consteval bool des_bypasses_base() {
  if constexpr (type_scan_v<T>.inherits_members_) {
    return !des_bypassed_base_error_v<Ctx, T>.empty();
  } else {
    return false;
  }
}

template <typename Ctx, typename T>
consteval bool des_verbatim() {
  if constexpr (std::is_reference_v<T>) {
    return false;  // rejected with a message by the parent
  } else if constexpr (!is_known_deserialize_v<Ctx, T>) {
    return false;  // a user overload
  } else if constexpr (!is_generic_deserialize_v<Ctx, T>) {
    return des_container_verbatim<Ctx, T>();
  } else if constexpr (des_enum_type_checks_v<Ctx, T>) {
    return false;
  } else if constexpr (std::is_same_v<T, bool>) {
    return !checks_values_v<Ctx>;  // only 0 and 1 are valid
  } else if constexpr (checks_values_v<Ctx> && has_consistency_check_v<T>) {
    return false;
  } else if constexpr (is_indexed_v<T>) {
    return des_verbatim_v<Ctx, typename T::value_type>;
  } else if constexpr (std::is_pointer_v<T> || is_pointer_v<T>) {
    return false;
  } else if constexpr (std::is_array_v<T>) {
    return des_verbatim_v<Ctx, std::remove_extent_t<T>>;
  } else if constexpr (std::is_scalar_v<T>) {
    return !has_byte_order_v<T> || word_verbatim_v<Ctx, T>;
  } else if constexpr (is_strong_v<T> && std::numeric_limits<T>::is_integer) {
    // Converted by the generic convert_endian_and_ptr.
    return word_verbatim_v<Ctx, T>;
  } else if constexpr (is_strong_v<T>) {
    return des_verbatim_v<Ctx, typename T::value_t>;
  } else if constexpr (is_reflected_aggregate_v<T>) {
    if constexpr (des_enum_member_checks_v<Ctx, T> ||
                  des_skipped_member_checks<Ctx, T>()) {
      return false;
    } else if constexpr (des_bypasses_base<Ctx, T>()) {
      return false;  // not skipped, so that the static_assert sees it
    } else if constexpr (bit_fields_v<T>.size() != 0U &&
                         endian_conversion_necessary<Ctx::MODE>()) {
      return false;  // not skipped, so that the static_assert sees it
    } else {
      auto r = true;
      template for (constexpr auto m : fields_v<T>) {
        r = r && des_verbatim_v<Ctx, field_type_t<m>>;
      }
      return r;
    }
  } else if constexpr (is_cista_members_type_v<T>) {
    return !des_enum_member_checks_v<Ctx, T> &&
           cista_members_error_v<T>.empty() &&  // else visit: static_assert
           all_des_verbatim<Ctx>(cista_members_types_t<T>{});
  } else if constexpr (to_tuple_works_v<T>) {
    return false;
  } else {
    // The generic hooks do nothing for a union. A class is not skipped, so that
    // the static_assert in check_can_be_loaded sees it.
    return !std::is_class_v<T>;
  }
}

template <typename Ctx, typename T>
inline constexpr auto load_node_v =
    make_node(^^is_known_deserialize_v, ^^Ctx, ^^T);

template <typename Ctx, typename T>
inline constexpr auto load_facts_v = find_facts(^^load_node_v, ^^Ctx, ^^T);

// True if no function of the user takes part in loading a T.
template <typename Ctx, typename T>
inline constexpr bool loaded_by_cista_v = !load_facts_v<Ctx, T>.unknown_;

// True if loading a T can write to the buffer: to convert a number or a raw
// pointer, or in a function of the user.
template <typename Ctx, typename T>
inline constexpr bool may_write_v =
    endian_conversion_necessary<Ctx::MODE>() || load_facts_v<Ctx, T>.unknown_ ||
    load_facts_v<Ctx, T>.raw_pointer_ || load_facts_v<Ctx, T>.raw_block_;

// ---- Can the first pass change what it has already checked?
//
// It writes numbers (converted endianness) and raw pointers where it finds
// them. In a valid buffer every byte belongs to one object. In a crafted one, a
// container can point to memory that another object uses, too: then these
// writes change that object after its own checks. Only a second pass finds
// that, or an ordered_context, which makes sure that no two objects share
// memory. Until then, nothing may rely on an earlier check except for the code
// that directly follows it, and an object that is not consistent is no error.
template <typename Ctx, typename T>
inline constexpr bool conversions_may_overwrite_v =
    may_write_v<Ctx, T> &&
    (load_facts_v<Ctx, T>.unknown_ || load_facts_v<Ctx, T>.block_ ||
     load_facts_v<Ctx, T>.consistency_check_);

// True if the check_ptr of T and Cista's check_state for T cover everything
// that T's recurse visits: members and elements lie in checked memory then,
// and need no bounds and alignment check of their own. User overloads and a
// cista_members() function of the user could point anywhere.
template <typename Ctx, typename T>
consteval bool des_children_checked() {
#if defined(CISTA_NO_CHECK_ELISION)
  return false;
#else
  if constexpr (std::is_array_v<T>) {
    return true;
  } else if constexpr (has_cista_members_v<T> && !is_from_cista(^^T)) {
    return false;
  } else {
    return checks_children_v<Ctx, T>;
  }
#endif
}

template <typename Ctx, typename T>
inline constexpr bool des_children_checked_v = des_children_checked<Ctx, T>();

// True if convert_endian_and_ptr for T is the one of a Cista container with
// pointer members, and *el has been checked: its members need no check then.
// (Not for a class derived from a container, indexed<T> for example: for those,
// the generic function is called, although convert_own_fields would accept it.)
template <typename Ctx, typename T>
inline constexpr bool converts_own_fields_v =
    des_children_checked_v<Ctx, T> &&
    picked_convert_v<Ctx, T> == picked::container &&
    requires(Ctx const& c, T* el) {
      convert_own_fields(c, el, object_checked{});
    };

// The second pass finds objects that the first pass has changed after their
// checks, and with DEEP_CHECK it follows non-owning pointers. It has nothing to
// do if neither is possible and no user overload could do something else.
template <typename Ctx, typename T>
inline constexpr bool needs_second_pass_v =
#if defined(CISTA_NO_PTR_ELISION)
    true;
#else
    (is_mode_enabled(Ctx::MODE, mode::DEEP_CHECK) &&
     (load_facts_v<Ctx, T>.unknown_ || load_facts_v<Ctx, T>.pointer_)) ||
    conversions_may_overwrite_v<Ctx, T>;
#endif

// True if a predicting_context can take the place of Ctx, and there would be no
// second pass with DeepCtx. Not if a function of the user takes part, and not
// if loading writes to the buffer: then it could not start again.
template <typename Ctx, typename DeepCtx, typename T>
inline constexpr bool can_predict_v =
#if defined(CISTA_NO_PREDICTION)
    false;
#else
    is_mode_disabled(Ctx::MODE, mode::UNCHECKED) &&
    sizeof(std::uintptr_t) == sizeof(std::uint64_t) && !may_write_v<Ctx, T> &&
    (is_mode_disabled(Ctx::MODE, mode::DEEP_CHECK) ||
     !needs_second_pass_v<DeepCtx, T>);
#endif

// True if an ordered_context can take the place of Ctx for the first pass, and
// could make the second one, with DeepCtx, unnecessary. Not if a function of
// the user takes part in either of them: it could access other objects, which
// have not been converted yet. This includes cista_is_consistent(), and
// cista_members(), which could return members of other objects.
template <typename Ctx, typename DeepCtx, typename T>
inline constexpr bool can_follow_order_v =
#if defined(CISTA_NO_BLOCK_ORDER)
    false;
#else
    is_mode_disabled(Ctx::MODE, mode::UNCHECKED | mode::DEEP_CHECK) &&
    needs_second_pass_v<DeepCtx, T> &&
    !(load_facts_v<Ctx, T>.unknown_ || load_facts_v<Ctx, T>.user_members_ ||
      load_facts_v<DeepCtx, T>.unknown_ ||
      load_facts_v<DeepCtx, T>.user_members_);
#endif

#else

template <typename Ctx, typename T>
inline constexpr bool des_verbatim_v = false;

template <typename Ctx, typename T>
inline constexpr bool has_user_load_hooks_v = true;  // visit everything

template <typename Ctx, typename T>
constexpr bool des_skip_children() {
  return false;
}

template <typename Ctx, typename T>
inline constexpr bool calls_generic_deserialize_v = false;

template <typename Ctx, typename T>
inline constexpr bool des_children_checked_v = false;

// (deserialize has checked every container, see checks_object.)
template <typename Ctx, typename T>
inline constexpr bool converts_own_fields_v = picks_own_convert<Ctx, T>::value;

template <typename Ctx, typename T>
inline constexpr bool needs_second_pass_v = true;

template <typename Ctx, typename DeepCtx, typename T>
inline constexpr bool can_follow_order_v = false;

#endif

// True if deserialize(c, el) for a T checks that *el lies in the buffer.
//
// The analyses leave this check out for every object whose parent covers it.
// Without them, it is left out by type: for a type that deserialize itself
// neither reads nor writes. (A function of the user that visits elements has to
// check their memory, for example with c.check_ptr(ptr, size).)
template <typename T>
constexpr bool checks_object() {
#if CISTA_HAS_REFLECTION
  return true;
#else
  if constexpr (std::is_pointer_v<T> || std::is_same_v<T, bool>) {
    return true;
  } else {
    return !std::is_scalar_v<T> && !is_strong_v<T> && !is_indexed_v<T> &&
           !to_tuple_works_v<T>;
  }
#endif
}

template <typename T>
inline constexpr bool checks_object_v = checks_object<T>();

}  // namespace cista::detail
