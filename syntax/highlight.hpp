#ifndef DANA_SYNTAX_HIGHLIGHT_HPP
#define DANA_SYNTAX_HIGHLIGHT_HPP

// Tree-sitter highlighting: parse a buffer with a bundled grammar and map its
// highlight query captures to semantic token spans. Offsets are byte offsets
// into the input text; callers convert them to display cells.

#include "language.hpp"

#include <cstddef>
#include <string_view>
#include <vector>

namespace dana::syntax {

    struct [[nodiscard]] highlight_span {
        std::size_t begin = 0;
        std::size_t end   = 0;
        token_kind  kind  = token_kind::plain;
    };

    // Highlight `text` as `language` (a canonical name or alias). Unknown
    // languages and parse failures return an empty span list, which callers
    // treat as plain text. Results are cached per thread.
    [[nodiscard]] std::vector<highlight_span> highlight(std::string_view language, std::string_view text);

    // Map a tree-sitter capture name (without the leading `@`) to a token kind.
    [[nodiscard]] token_kind token_kind_for_capture(std::string_view capture);

} // namespace dana::syntax

#endif // DANA_SYNTAX_HIGHLIGHT_HPP
