#pragma once

#include "../base.hpp"
#include "../node.hpp"

#include <string>
#include <string_view>
#include <tuple>
#include <vector>

namespace dana::ui {

    struct box {
        direction         dir = direction::vertical;
        std::vector<node> children;
        std::string       title;
    };

    template <>
    inline constexpr bool is_component_v<box> = true;

#if !DANA_UI_HAS_REFLECTION
    template <>
    struct fields<box> {
        [[maybe_unused]] static constexpr std::string_view kind = "box";

        static auto get() {
            return std::tuple{
              field{     "dir",      &box::dir},
              field{"children", &box::children},
              field{   "title",    &box::title},
            };
        }
    };
#endif

    inline std::string render_text(box const& value) {
        std::string out;
        for (auto const& child : value.children) {
            auto const text = child.text();
            if (text.empty()) {
                continue;
            }
            if (!out.empty() && out.back() != '\n') {
                out += '\n';
            }
            out += text;
        }
        return out;
    }

} // namespace dana::ui
