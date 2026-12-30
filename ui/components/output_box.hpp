#pragma once

#include "../base.hpp"
#include "../node.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

namespace dana::ui {

    struct output_box {
        std::string       id;
        std::vector<node> children;
        std::string       title;
        std::string       agent;
        std::string       model;
        std::int64_t      duration_ms = -1;
        std::int64_t      exit_code   = -1;
        bool              folded      = false;
    };

    template <>
    inline constexpr bool is_component_v<output_box> = true;

#if !DANA_UI_HAS_REFLECTION
    template <>
    struct fields<output_box> {
        [[maybe_unused]] static constexpr std::string_view kind = "output_box";

        static auto get() {
            return std::tuple{
              field{         "id",          &output_box::id},
              field{   "children",    &output_box::children},
              field{      "title",       &output_box::title},
              field{      "agent",       &output_box::agent},
              field{      "model",       &output_box::model},
              field{"duration_ms", &output_box::duration_ms},
              field{  "exit_code",   &output_box::exit_code},
              field{     "folded",      &output_box::folded},
            };
        }
    };
#endif

    inline std::string render_text(output_box const& value) {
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
