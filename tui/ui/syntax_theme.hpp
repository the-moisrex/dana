#ifndef DANA_TUI_UI_SYNTAX_THEME_HPP
#define DANA_TUI_UI_SYNTAX_THEME_HPP

// Maps the shared syntax token classes onto the TUI palette. Kept separate
// from `theme` so the semantic colors live in one place and the Markdown and
// output renderers can share them.

#include "../../syntax/language.hpp"
#include "../types.hpp"

namespace dana::tui {

    struct theme;

    class [[nodiscard]] syntax_theme {
      public:
        [[nodiscard]] style const& for_kind(syntax::token_kind kind) const noexcept;

      private:
        friend syntax_theme make_syntax_theme(theme const& palette, style const& base);

        style base_{};
        style keyword_{};
        style type_{};
        style string_{};
        style number_{};
        style comment_{};
        style function_{};
        style operator_style_{};
        style punctuation_{};
        style preprocessor_{};
        style variable_{};
        style property_{};
        style constant_{};
        style tag_{};
        style attribute_{};
        style added_{};
        style removed_{};
    };

    // Build the syntax palette from the app theme. `base` is the code block
    // style (including its background), so every token keeps the block fill.
    [[nodiscard]] syntax_theme make_syntax_theme(theme const& palette, style const& base);

} // namespace dana::tui

#endif // DANA_TUI_UI_SYNTAX_THEME_HPP
