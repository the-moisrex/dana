#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace dana::cpp_core {

    // One lexical token. `text` is empty for literals (including raw strings), so
    // a pattern cannot accidentally span a string or character literal. `line` is
    // 1-based relative to the code passed to tokenize().
    struct [[nodiscard]] token {
        std::string text;
        std::size_t line = 0;
    };

    // A C++ snippet recovered from raw text or a Markdown fence. `first_line` is
    // the source line of the first code line, so evidence can point at the
    // original file when the context came from `.symbol`/`.files`.
    struct [[nodiscard]] snippet_block {
        std::string label;
        std::size_t first_line = 1;
        std::string code;
    };

    // Extract fenced cpp/c++/cc/cxx/h/hpp blocks from Markdown context. When no
    // such fence exists, untagged fences are used; when there are no fences at
    // all, the whole text is one block. `.symbol`'s "File: path:line" header and
    // "  12: code" line prefixes are understood and stripped.
    // todo: we should make this generalize so it supports all programming languages, then we can guess the language; we can use std::generator or something like that even.
    [[nodiscard]] std::vector<snippet_block> extract_cpp_blocks(std::string_view text);

    // Tokenize C++ with libclang when the build found it, falling back to the
    // small scanner used by the earlier cgindex versions. Never throws: a parse
    // failure in libclang falls back to the scanner.
    [[nodiscard]] std::vector<token> tokenize(std::string_view code);

    // The scanner behind tokenize(), exposed for tests. It skips comments,
    // literals and inactive `#if 0` ranges, and keeps line numbers stable.
    [[nodiscard]] std::vector<token> tokenize_fallback(std::string_view code);

} // namespace dana::cpp_core
