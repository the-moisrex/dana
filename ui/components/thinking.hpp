#pragma once

#include "../base.hpp"

#include <string>
#include <string_view>
#include <tuple>

namespace dana::ui {

    struct thinking {
        std::string id;
        std::string text;
        bool        expanded = false;
    };

    template <>
    inline constexpr bool is_component_v<thinking> = true;

    template <>
    inline constexpr bool is_ui_only_v<thinking> = true;

#if !DANA_UI_HAS_REFLECTION
    template <>
    struct fields<thinking> {
        [[maybe_unused]] static constexpr std::string_view kind = "thinking";

        static auto get() {
            return std::tuple{
              field{      "id",       &thinking::id},
              field{    "text",     &thinking::text},
              field{"expanded", &thinking::expanded},
            };
        }
    };
#endif

    inline std::string render_text(thinking const& value) {
        return value.text;
    }

} // namespace dana::ui
