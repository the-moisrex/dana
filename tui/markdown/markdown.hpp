#pragma once

// A small Markdown renderer for assistant messages. It handles the block
// constructs a chat reply actually uses (headings, fenced code, lists,
// blockquotes, rules, tables) and the usual inline emphasis, code and links,
// mapping each to a themed style.
//
// The returned lines are already wrapped to the requested width, so callers
// paint them without re-wrapping: re-wrapping would drop the indentation the
// renderer adds for lists, quotes and code.

#include "../text.hpp"
#include "../types.hpp"
#include "../ui/syntax_theme.hpp"

#include <string_view>
#include <vector>

namespace dana::tui {

    struct theme;

    struct [[nodiscard]] markdown_theme {
        style        base{};
        style        heading[6]{};
        style        code{};
        style        code_block{};
        style        code_fence{};
        style        link{};
        style        link_url{};
        style        quote{};
        style        quote_bar{};
        style        bullet{};
        style        rule{};
        style        table_border{};
        style        table_header{};
        style        badge_success{};
        style        badge_error{};
        style        badge_warning{};
        style        badge_info{};
        style        badge_neutral{};
        style        badge_tool{};
        syntax_theme syntax{};
    };

    // Build the Markdown palette from the app theme. `base` is the style the
    // surrounding block paints with (usually the surface style).
    [[nodiscard]] markdown_theme make_markdown_theme(theme const& t, style const& base);

    // Render Markdown to styled lines wrapped to `width` display columns.
    [[nodiscard]] std::vector<styled_line> render_markdown(std::string_view text, int width, markdown_theme const& md);

    // Render text as preformatted lines: every source line stays on its own
    // row, indentation is preserved, and long lines hard-wrap. This is the
    // right shape for command output that is not Markdown (for example the
    // line-numbered listing `.read` prints), where paragraph joining would
    // destroy the line structure.
    [[nodiscard]] std::vector<styled_line>
    render_preformatted(std::string_view text, int width, markdown_theme const& md, std::string_view language = {});

    // Render only inline Markdown (code, emphasis, strike, links). Block markers
    // like `#`, `-` or `>` stay literal, which is what a user message wants: its
    // wording is formatted but its syntax is not reinterpreted.
    [[nodiscard]] std::vector<styled_line>
    render_inline(std::string_view text, int width, markdown_theme const& md, style const& base);

} // namespace dana::tui
