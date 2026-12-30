#pragma once

#include "../base.hpp"

#include <string>
#include <string_view>
#include <tuple>

namespace dana::ui {

    struct alert {
        severity    level = severity::info;
        std::string title;
        std::string body;
    };

    template <>
    inline constexpr bool is_component_v<alert> = true;

#if !DANA_UI_HAS_REFLECTION
    template <>
    struct fields<alert> {
        [[maybe_unused]] static constexpr std::string_view kind = "alert";

        static auto get() {
            return std::tuple{
              field{.name = "level", .member = &alert::level},
              field{.name = "title", .member = &alert::title},
              field{ .name = "body",  .member = &alert::body},
            };
        }
    };
#endif

    inline std::string render_text(alert const& value) {
        std::string out;
        if (!value.title.empty()) {
            out += value.title;
            out += '\n';
        }
        out += value.body;
        return out;
    }

} // namespace dana::ui
