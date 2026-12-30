#pragma once

#include "../base.hpp"

#include <string>
#include <string_view>
#include <tuple>

namespace dana::ui {

    struct input {
        std::string text;
        std::string placeholder;
        bool        focused   = true;
        bool        multiline = true;
    };

    template <>
    inline constexpr bool is_component_v<input> = true;

    template <>
    inline constexpr bool is_ui_only_v<input> = true;

#if !DANA_UI_HAS_REFLECTION
    template <>
    struct fields<input> {
        [[maybe_unused]] static constexpr std::string_view kind = "input";

        static auto get() {
            return std::tuple{
              field{       "text",        &input::text},
              field{"placeholder", &input::placeholder},
              field{    "focused",     &input::focused},
              field{  "multiline",   &input::multiline},
            };
        }
    };
#endif

    inline std::string render_text(input const& value) {
        return value.text.empty() ? value.placeholder : value.text;
    }

} // namespace dana::ui
