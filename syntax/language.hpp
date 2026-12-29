#ifndef DANA_SYNTAX_LANGUAGE_HPP
#define DANA_SYNTAX_LANGUAGE_HPP

// Language detection and token classes shared by the TUI highlighter and the
// tree-sitter tooling layer. This module has no dependency on the TUI or the
// engine's tool runtime.

#include <cstddef>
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

    enum class [[nodiscard]] language_id : std::uint8_t {
        none = 0,
        c,
        cpp,
        python,
        javascript,
        json,
        bash,
        rust,
        go,
        diff,
        yaml,
        count,
    };

    [[nodiscard]] constexpr std::size_t language_count() noexcept {
        return static_cast<std::size_t>(language_id::count);
    }

    // Resolve a name or alias to a stable language id. Returns language_id::none
    // when nothing matches.
    [[nodiscard]] language_id      language_id_for_name(std::string_view name);
    [[nodiscard]] std::string_view language_name(language_id language) noexcept;
    // Resolve a file path by its extension (or a known dotfile) without
    // allocating a language-name string. Returns language_id::none when the
    // path is not one of the bundled languages.
    [[nodiscard]] language_id language_id_for_path(std::string_view path) noexcept;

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
