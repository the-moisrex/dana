#pragma once

#include "../base.hpp"

#include <string>
#include <string_view>
#include <tuple>

namespace dana::ui {

    struct notification {
        std::string                    title;
        std::string                    body;
        severity                       level = severity::info;
        std::copyable_function<void()> on_click;
        std::copyable_function<void()> on_close;
    };

    template <>
    inline constexpr bool is_component_v<notification> = true;

#if !DANA_UI_HAS_REFLECTION
    template <>
    struct fields<notification> {
        [[maybe_unused]] static constexpr std::string_view kind = "notification";

        static auto get() {
            return std::tuple{
              field{   .name = "title",    .member = &notification::title},
              field{    .name = "body",     .member = &notification::body},
              field{   .name = "level",    .member = &notification::level},
              field{.name = "on_click", .member = &notification::on_click},
              field{.name = "on_close", .member = &notification::on_close},
            };
        }
    };
#endif

    template <>
    inline constexpr bool is_ui_only_v<notification> = true;

    inline std::string render_text(notification const& value) {
        std::string out;
        if (!value.title.empty()) {
            out += value.title;
            out += '\n';
        }
        out += value.body;
        return out;
    }

} // namespace dana::ui
