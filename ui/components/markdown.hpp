#pragma once

#include "../base.hpp"

#include <string>
#include <string_view>
#include <tuple>

namespace dana::ui {

    struct markdown {
        std::string text;
    };

    template <>
    inline constexpr bool is_component_v<markdown> = true;

#if !DANA_UI_HAS_REFLECTION
    template <>
    struct fields<markdown> {
        [[maybe_unused]] static constexpr std::string_view kind = "markdown";

        static auto get() {
            return std::tuple{
              field{.name = "text", .member = &markdown::text}
            };
        }
    };
#endif

    inline std::string render_text(markdown const& value) {
        return value.text;
    }

} // namespace dana::ui
