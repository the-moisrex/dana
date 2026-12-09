#pragma once

// Text shaping for the TUI: UTF-8, display width, styled spans/lines and
// wrapping. Markdown lives in `markdown/`.

#include "types.hpp"

#include <string>
#include <string_view>
#include <vector>

namespace dana::tui {

    struct [[nodiscard]] styled_span {
        std::string text;
        style       st{};
    };

    struct [[nodiscard]] styled_line {
        std::vector<styled_span> spans;

        [[nodiscard]] int width() const;
        void              append(std::string_view text, style const& st);
    };

    [[nodiscard]] styled_line line_of(std::string_view text, style const& st);

    // Wrap a sequence of styled lines to `width` display columns. Existing
    // newlines are already separate lines; long lines are split at the last
    // space before the limit, or hard-split when a word is too long.
    [[nodiscard]] std::vector<styled_line> wrap_lines(std::vector<styled_line> const& lines, int width);

    // Split a UTF-8 string on '\n'.
    [[nodiscard]] std::vector<std::string> split_newlines(std::string_view text);

} // namespace dana::tui
