#pragma once

// The semantic palette. Components never hard-code a colour; they ask the theme
// for a role, so a light theme or a different accent is a one-file change.

#include "../types.hpp"

namespace dana::tui {

    struct [[nodiscard]] theme {
        color bg;
        color panel;
        color surface;
        color fg;
        color muted;
        color accent;
        color user;
        color assistant;
        color tool;
        color success;
        color error;
        color border;
        color code_bg;
        color code_fg;
        color link;
        color quote;
        color selection;
        color thinking;

        [[nodiscard]] style base() const noexcept {
            return style{fg, bg, 0};
        }

        [[nodiscard]] style panel_style() const noexcept {
            return style{fg, panel, 0};
        }

        // The raised block a chat message (or the composer) sits on.
        [[nodiscard]] style surface_style() const noexcept {
            return style{fg, surface, 0};
        }

        [[nodiscard]] style dim() const noexcept {
            return style{muted, bg, 0};
        }

        [[nodiscard]] style border_style() const noexcept {
            return style{border, bg, 0};
        }

        [[nodiscard]] style accent_style() const noexcept {
            return style{accent, bg, attr_bold};
        }

        [[nodiscard]] style code_style() const noexcept {
            return style{code_fg, code_bg, 0};
        }
    };

    [[nodiscard]] theme make_theme();

} // namespace dana::tui
