#pragma once

#include "../base.hpp"

#include <string>
#include <string_view>
#include <tuple>

namespace dana::ui {

    struct cli {
        std::string id;
        std::string text;
        bool        plain  = true;
        bool        folded = false;
    };

    template <>
    inline constexpr bool is_component_v<cli> = true;

#if !DANA_UI_HAS_REFLECTION
    template <>
    struct fields<cli> {
        [[maybe_unused]] static constexpr std::string_view kind = "cli";

        static auto get() {
            return std::tuple{
              field{    "id",     &cli::id},
              field{  "text",   &cli::text},
              field{ "plain",  &cli::plain},
              field{"folded", &cli::folded},
            };
        }
    };
#endif

    inline std::string render_text(cli const& value) {
        return value.text;
    }

} // namespace dana::ui
