#ifndef DANA_SYNTAX_LANGUAGE_HPP
#define DANA_SYNTAX_LANGUAGE_HPP

// Language detection and token classes shared by the TUI highlighter and the
// tree-sitter tooling layer. This module has no dependency on the TUI or the
// engine's tool runtime.

#include <cstdint>
#include <string>
#include <string_view>

namespace dana::syntax {

    enum class [[nodiscard]] token_kind : std::uint8_t {
        plain,
        keyword,
        type,
        string,
        number,
        comment,
        function,
        operator_,
        punctuation,
        preprocessor,
        variable,
        property,
        constant,
        tag,
        attribute,
        added,
        removed,
    };

    // Resolve a fence info string, file path, or content sample to a canonical
    // bundled language name. Returns an empty string when nothing matches.
    [[nodiscard]] std::string      language_for_fence(std::string_view info);
    [[nodiscard]] std::string      language_for_path(std::string_view path);
    [[nodiscard]] std::string_view language_for_content(std::string_view text);

    // Resolve a name or alias to the canonical bundled name, or empty.
    [[nodiscard]] std::string canonical_language(std::string_view name);
    [[nodiscard]] bool        is_supported_language(std::string_view name);

} // namespace dana::syntax

#endif // DANA_SYNTAX_LANGUAGE_HPP
