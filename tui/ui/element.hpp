#pragma once

// A small layout tree: boxes (vertical/horizontal stacks), text, fills and
// spacers. Layout and paint are separate pure passes over the same tree, which
// keeps the app's `view()` free of drawing code.

#include "../screen/screen.hpp"
#include "../text.hpp"
#include "../types.hpp"

#include <string>
#include <vector>
#include <cstdint>

namespace dana::tui {

    enum struct [[nodiscard]] direction : std::uint8_t {
        vertical,
        horizontal,
    };

    struct [[nodiscard]] element {
        enum struct [[nodiscard]] kind : std::uint8_t {
            box,
            text,
            fill,
            spacer,
        } k = kind::box;

        direction                dir    = direction::vertical;
        int                      height = 0; // fixed when > 0, flex when 0
        int                      width  = 0; // fixed when > 0, flex when 0
        int                      flex   = 1;
        int                      pad_x  = 0;
        int                      pad_y  = 0;
        bool                     border = false;
        std::string              title;
        style                    st{};
        std::vector<element>     children;
        std::vector<styled_line> lines;
        int                      scroll = 0;
        bool                     wrap   = true;
        bool                     bottom = false;
        rect                     r{};
    };

    [[nodiscard]] element box(direction dir, std::vector<element> children, int height = 0, int flex = 1);
    [[nodiscard]] element text(std::vector<styled_line> lines, int height = 0, int flex = 1);
    [[nodiscard]] element fill(style const& st, int height = 0, int flex = 1);
    [[nodiscard]] element spacer(int flex = 1);

    void layout(element& node, rect const& area);
    void paint(element const& node, screen& target);

} // namespace dana::tui
