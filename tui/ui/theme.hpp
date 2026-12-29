#pragma once

// The semantic palette. Components never hard-code a color; they ask the theme
// for a role, so a light theme or a different accent is a one-file change.

#include "../terminal/palette.hpp"
#include "../types.hpp"

#include <span>
#include <string_view>
#include <vector>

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
        color warning;
        color error;
        color border;
        color code_bg;
        color code_fg;
        color link;
        color quote;
        color selection;
        color thinking;
        color syn_keyword;
        color syn_type;
        color syn_string;
        color syn_number;
        color syn_comment;
        color syn_function;
        color syn_operator;
        color syn_constant;
        color syn_variable;
        color syn_property;
        color syn_preprocessor;
        color syn_tag;
        color syn_attribute;
        color syn_added;
        color syn_removed;

        // todo: either make these free functions, or make them the colors above private.
        [[nodiscard]] style base() const noexcept {
            return style{.fg = fg, .bg = bg, .attrs = 0};
        }

        [[nodiscard]] style panel_style() const noexcept {
            return style{.fg = fg, .bg = panel, .attrs = 0};
        }

        // The raised block a chat message (or the composer) sits on.
        [[nodiscard]] style surface_style() const noexcept {
            return style{.fg = fg, .bg = surface, .attrs = 0};
        }

        [[nodiscard]] style dim() const noexcept {
            return style{.fg = muted, .bg = bg, .attrs = 0};
        }

        [[nodiscard]] style border_style() const noexcept {
            return style{.fg = border, .bg = bg, .attrs = 0};
        }

        [[nodiscard]] style accent_style() const noexcept {
            return style{.fg = accent, .bg = bg, .attrs = attr_bold};
        }

        [[nodiscard]] style code_style() const noexcept {
            return style{.fg = code_fg, .bg = code_bg, .attrs = 0};
        }
    };

    struct [[nodiscard]] theme_entry {
        std::string_view name;
        std::string_view description;
        theme            value;
    };

    [[nodiscard]] std::string_view             default_theme_name() noexcept;
    [[nodiscard]] std::span<theme_entry const> all_themes() noexcept;
    [[nodiscard]] bool                         has_theme(std::string_view name) noexcept;
    [[nodiscard]] theme                        make_theme(std::string_view name = default_theme_name());

    // Build the "terminal" theme from a queried palette. Missing palette entries
    // fall back to ANSI indexed colors, and a palette without fg/bg uses the
    // terminal's own default colors directly (no truecolor derivation).
    [[nodiscard]] theme make_terminal_theme(terminal_palette const& palette);

    // The palette discovered at startup; make_theme("terminal") reads this.
    void                                  set_terminal_palette(terminal_palette const& palette);
    [[nodiscard]] terminal_palette const& current_terminal_palette() noexcept;

} // namespace dana::tui
