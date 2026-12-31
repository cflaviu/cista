#pragma once

#include <cstddef>
#include <array>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>

#include "cista/force_inline.h"
#include "cista/reflection/arity.h"
#include "cista/reflection/backend.h"
#include "cista/reflection/to_tuple.h"

namespace cista {

namespace detail {

template <typename T>
struct is_std_array : std::false_type {};

template <typename T, std::size_t N>
struct is_std_array<std::array<T, N>> : std::true_type {};

#if CISTA_HAS_BINDING_PACKS
template <typename T>
constexpr auto count_bindings(T& t) {
  auto& [... p] = t;
  return std::integral_constant<std::size_t, sizeof...(p)>{};
}
#endif

// arity() is the last resort: it tries every element of an array, also of a C
// array that is a member. With a large array, this takes minutes and gigabytes.
template <typename T>
constexpr std::size_t count_visited_members() {
  if constexpr (!std::is_class_v<T> || !to_tuple_works_v<T>) {
    return 0U;
  } else if constexpr (has_cista_members_v<T>) {
    return std::tuple_size_v<decltype(std::declval<T&>().cista_members())>;
#if CISTA_HAS_REFLECTION
  } else if constexpr (reflect_members_v<T>) {
    return fields_v<T>.size();
#endif
  } else if constexpr (is_std_array<T>::value) {
    return std::tuple_size_v<T>;
  } else {
#if CISTA_HAS_BINDING_PACKS
    return decltype(count_bindings(std::declval<T&>()))::value;
#else
    return arity<T>();
#endif
  }
}

// True for types with many members. The code that saves and loads a member is
// forced into the function for the struct, where it is fastest. With many
// members, the compiler would need too much time for these functions: then
// every type of member has one function.
template <typename T>
inline constexpr bool is_wide_v =
    (count_visited_members<std::remove_cv_t<T>>() > 16U);

// Calls fn(member) for every member of t, in order. Without a tuple: it would
// cost compile time, and std::apply is not always inlined.
template <typename T, typename Fn>
CISTA_FORCE_INLINE constexpr void for_each_member(T& t, Fn&& fn) {
  using Type = std::remove_const_t<T>;
  if constexpr (has_cista_members_v<Type>) {
    std::apply([&](auto&&... args) CISTA_LAMBDA_INLINE { (fn(args), ...); },
               to_tuple(t));
#if CISTA_HAS_REFLECTION
  } else if constexpr (reflect_members_v<Type>) {
    template for (constexpr auto m : fields_v<Type>) { fn(t.[:m:]); }
#endif
  } else {
#if CISTA_HAS_BINDING_PACKS
    auto& [... p] = t;
    (fn(*__builtin_addressof(p)), ...);  // no bit-fields: see with_members
#else
    with_members(t,
                 [&](auto&... args) CISTA_LAMBDA_INLINE { (fn(args), ...); });
#endif
  }
}

// Calls fn(a_member, b_member) for every member pair. Used by equal_to.
template <typename T, typename Fn>
constexpr bool all_members_of_both(T const& a, T const& b, Fn&& fn) {
  using Type = std::remove_const_t<T>;
  static_cast<void>(sizeof(Type));
#if CISTA_HAS_REFLECTION
  if constexpr (reflect_members_v<Type>) {
    auto r = true;
    template for (constexpr auto m : fields_v<Type>) {
      if (r && !fn(a.[:m:], b.[:m:])) {
        r = false;
      }
    }
    template for (constexpr auto m : bit_fields_v<Type>) {
      r = r && a.[:m:] == b.[:m:];
    }
    return r;
  } else
#endif
#if CISTA_HAS_BINDING_PACKS
      if constexpr (!has_cista_members_v<Type>) {
    auto& [... pa] = a;
    auto& [... pb] = b;
    return (fn(*__builtin_addressof(pa), *__builtin_addressof(pb)) && ...);
  } else
#endif
  {
    auto const ta = to_tuple(a);
    auto const tb = to_tuple(b);
    return std::apply(
        [&](auto&&... x) {
          return std::apply([&](auto&&... y) { return (fn(x, y) && ...); }, tb);
        },
        ta);
  }
}

template <typename... Ts>
struct type_list {};

// The types that a tuple of references refers to (cv removed).
template <typename Tuple>
struct referenced_types;

template <typename... Ts>
struct referenced_types<std::tuple<Ts...>> {
  using type = type_list<std::remove_cv_t<std::remove_reference_t<Ts>>...>;
};

template <typename T>
using cista_members_types_t = typename referenced_types<
    decltype(std::declval<T&>().cista_members())>::type;

#if CISTA_HAS_REFLECTION
template <typename T, std::size_t... I>
type_list<std::remove_cvref_t<field_type_t<fields_v<T>[I]>>...>
    reflected_member_types(std::index_sequence<I...>);
#endif

// Returns the list of the types of its arguments (cv removed).
struct list_types {
  template <typename... Ts>
  constexpr type_list<std::remove_cv_t<Ts>...> operator()(
      Ts&...) const noexcept {
    return {};
  }
};

template <typename T>
auto member_types_of(T& t) {
  using Type = std::remove_const_t<T>;
  if constexpr (has_cista_members_v<Type>) {
    return cista_members_types_t<Type>{};
#if CISTA_HAS_REFLECTION
  } else if constexpr (reflect_members_v<Type>) {
    return decltype(reflected_member_types<Type>(
        std::make_index_sequence<fields_v<Type>.size()>{})){};
#endif
  } else {
#if CISTA_HAS_BINDING_PACKS
    auto& [... p] = t;
    return type_list<
        std::remove_cvref_t<decltype(*__builtin_addressof(p))>...>{};
#else
    return with_members(t, list_types{});
#endif
  }
}

// The types of the members of T (cv removed), in order.
template <typename T>
using member_types_t = decltype(member_types_of(std::declval<T&>()));

#if CISTA_HAS_REFLECTION
// Calls fn(value) for every bit-field of t (by value: a bit-field cannot be
// bound to a reference).
template <typename T, typename Fn>
constexpr void for_each_bit_field_value(T const& t, Fn&& fn) {
  template for (constexpr auto m : bit_fields_v<std::remove_cv_t<T>>) {
    fn(static_cast<std::remove_cv_t<field_type_t<m>>>(t.[:m:]));
  }
}
#else
template <typename T, typename Fn>
constexpr void for_each_bit_field_value(T const&, Fn&&) {}
#endif

// What the comparison operators of CISTA_COMPARABLE compare: the members, then
// the values of the bit-fields (a tuple of references cannot hold them).
template <typename T>
constexpr auto comparable_members(T& t) {
#if CISTA_HAS_REFLECTION
  using Type = std::remove_const_t<T>;
  if constexpr (reflect_members_v<Type>) {
    if constexpr (bit_fields_v<Type>.size() != 0U) {
      return [&]<std::size_t... I>(std::index_sequence<I...>) {
        return std::tuple_cat(
            to_tuple(t),
            std::make_tuple(
                static_cast<
                    std::remove_cv_t<field_type_t<bit_fields_v<Type>[I]>>>(
                    t.[:bit_fields_v<Type>[I]:])...));
      }(std::make_index_sequence<bit_fields_v<Type>.size()>{});
    } else {
      return to_tuple(t);
    }
  } else
#endif
  {
    return to_tuple(t);
  }
}

}  // namespace detail

template <typename T, typename Fn>
CISTA_FORCE_INLINE void for_each_ptr_field(T& t, Fn&& fn) {
  if constexpr (std::is_pointer_v<T>) {
    if (t != nullptr) {
      for_each_ptr_field(*t, std::forward<Fn>(fn));
    }
  } else if constexpr (std::is_scalar_v<T>) {
    fn(t);
  } else {
    // Callbacks take auto&: hand them an lvalue pointer.
    detail::for_each_member(t, [&](auto& member) CISTA_LAMBDA_INLINE {
      auto* ptr = &member;
      fn(ptr);
    });
  }
}

template <typename T, typename Fn>
void for_each_field(T& t, Fn&& fn) {
  if constexpr (std::is_pointer_v<T>) {
    if (t != nullptr) {
      for_each_field(*t, std::forward<Fn>(fn));
    }
  } else if constexpr (std::is_scalar_v<T>) {
    fn(t);
  } else {
    detail::for_each_member(t, fn);
  }
}

template <typename T, typename Fn>
void for_each_field(Fn&& fn) {
  T t{};
  for_each_field<T>(t, std::forward<Fn>(fn));
}

#if CISTA_HAS_REFLECTION
// Calls fn(name, member) for every member of t (reflection builds only).
// Bases of extension types are named after their type.
template <typename T, typename Fn>
void for_each_field_named(T& t, Fn&& fn) {
  using Type = std::remove_const_t<T>;
  static_assert(detail::reflect_members_v<Type>,
                "for_each_field_named needs a type whose members are read "
                "with reflection (not cista_members(), arrays or tuples)");
  constexpr auto const& names = detail::field_names_v<Type>;
  auto i = std::size_t{0U};
  template for (constexpr auto m : detail::fields_v<Type>) {
    fn(std::string_view{names[i]}, t.[:m:]);
    ++i;
  }
}
#endif

}  // namespace cista
