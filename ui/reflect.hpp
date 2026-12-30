#pragma once

// Reflection seam for the UI component layer.
//
// GCC 16 implements P2996 behind `-freflection`; Clang does not yet. The
// component structs stay plain aggregates either way. On compilers without
// reflection, `fields<T>` supplies the same member list explicitly.

#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>

// `__cpp_impl_reflection` is defined by the compiler only when the reflection
// flag is active, so TUs compiled without it automatically take the fallback.
#if defined(__cpp_impl_reflection) && __cpp_impl_reflection >= 202'603L
#    define DANA_UI_HAS_REFLECTION 1
#    include <meta>
#else
#    define DANA_UI_HAS_REFLECTION 0
#endif

namespace dana::ui {

    template <class M>
    struct field {
        std::string_view name;
        M                member;
    };

    template <class M>
    field(std::string_view, M) -> field<M>;

    template <class T>
    struct fields; // fallback explicit member lists for non-reflecting compilers

#if DANA_UI_HAS_REFLECTION

    template <class C>
    consteval auto members_of() {
        return std::define_static_array(
          std::meta::nonstatic_data_members_of(^^C, std::meta::access_context::unchecked()));
    }

    template <class C>
    constexpr std::string_view kind_of() {
        return std::meta::identifier_of(^^C);
    }

    template <class C, class F>
    void for_each_member(C& value, F&& fn) {
        template for (constexpr auto member : members_of<std::remove_cvref_t<C>>()) {
            fn(std::meta::identifier_of(member), value.[:member:]);
        }
    }

    template <class C, class F>
    void for_each_member(C const& value, F&& fn) {
        template for (constexpr auto member : members_of<std::remove_cvref_t<C>>()) {
            fn(std::meta::identifier_of(member), value.[:member:]);
        }
    }

#else

    template <class C>
    constexpr std::string_view kind_of() {
        using T = std::remove_cvref_t<C>;
        return fields<T>::kind;
    }

    template <class C, class F>
    void for_each_member(C& value, F&& fn) {
        std::apply(
          [&](auto const&... entry) {
              (fn(entry.name, value.*(entry.member)), ...);
          },
          fields<std::remove_cvref_t<C>>::get());
    }

    template <class C, class F>
    void for_each_member(C const& value, F&& fn) {
        std::apply(
          [&](auto const&... entry) {
              (fn(entry.name, value.*(entry.member)), ...);
          },
          fields<std::remove_cvref_t<C>>::get());
    }

#endif

} // namespace dana::ui
