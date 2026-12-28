#pragma once

// The terminal's own color palette, discovered by querying OSC 10/11/4 (or
// left empty when the terminal does not answer). Kept separate from the theme
// so the terminal layer can parse replies without depending on the UI layer.

#include "../types.hpp"

#include <array>
#include <optional>
#include <string>
#include <string_view>

namespace dana::tui {

    struct [[nodiscard]] terminal_palette {
        std::optional<color>                 fg;
        std::optional<color>                 bg;
        std::array<std::optional<color>, 16> ansi{};
    };

    [[nodiscard]] bool empty(terminal_palette const& palette) noexcept;

    [[nodiscard]] bool complete(terminal_palette const& palette) noexcept;

    // The OSC query sequence asking for default fg/bg and ANSI colors 0..15.
    [[nodiscard]] std::string terminal_color_query();

    // Parse `rgb:RRRR/GGGG/BBBB` (1-4 hex digits per channel) or `#RRGGBB`.
    [[nodiscard]] std::optional<color> parse_osc_color(std::string_view spec);

    // Parse the body of an OSC reply (between `ESC ]` and BEL/ST).
    void parse_osc_palette_sequence(std::string_view body, terminal_palette& out);

    // Consume complete OSC replies from `pending`, leaving an incomplete reply
    // (or a trailing ESC) in `pending` for the next read.
    void consume_palette_responses(std::string& pending, terminal_palette& out);

} // namespace dana::tui
