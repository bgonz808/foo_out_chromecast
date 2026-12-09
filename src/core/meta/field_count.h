// The number of fields of an aggregate - its own members, not theirs: how many initializers it
// takes. For checks that a list covers every field of a struct (component/settings_scope.h: every
// setting of the cast picture has a scope; a field added without one fails the build).
#pragma once

#include <cstddef>
#include <utility>

namespace foc::meta {
namespace detail {

// Becomes any type, in an unevaluated initializer only (never called).
struct AnyField {
  template <typename T>
  // NOLINTNEXTLINE(google-explicit-constructor,hicpp-explicit-conversions,cppcoreguidelines-explicit-constructor,misc-explicit-constructor)
  operator T() const;
};

template <typename T, typename... Fields>
concept BraceInitializable = requires { T{std::declval<Fields>()...}; };

}  // namespace detail

template <typename T, typename... Fields>
[[nodiscard]] consteval std::size_t field_count() {
  if constexpr (detail::BraceInitializable<T, Fields..., detail::AnyField>) {
    return field_count<T, Fields..., detail::AnyField>();
  } else {
    return sizeof...(Fields);
  }
}

}  // namespace foc::meta
