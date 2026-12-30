#pragma once

// Offline code-intelligence helpers built on the shared tree-sitter layer and
// the multi-language symbol index. These are the fallback implementations used
// by `lsp.*` when no language server is available. The module has no dependency
// on `core/lsp`: positions are plain 1-based line/column values.

#include "../syntax/language.hpp"
#include "../syntax/symbols.hpp"

#include <cstddef>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace dana::toolkit {

    struct [[nodiscard]] code_location {
        std::filesystem::path path;
        std::size_t           line       = 0;
        std::size_t           column     = 0;
        std::size_t           end_line   = 0;
        std::size_t           end_column = 0;
    };

    struct [[nodiscard]] code_symbol {
        std::string           name;
        std::string           container;
        std::string           signature;
        std::filesystem::path path;
        std::size_t           line       = 0;
        std::size_t           column     = 0;
        std::size_t           end_line   = 0;
        std::size_t           end_column = 0;
        syntax::symbol_kind   kind       = syntax::symbol_kind::unknown;
    };

    struct [[nodiscard]] code_diagnostic {
        std::filesystem::path path;
        std::size_t           line       = 0;
        std::size_t           column     = 0;
        std::size_t           end_line   = 0;
        std::size_t           end_column = 0;
        std::string           severity   = "error";
        std::string           message;
        std::string           source = "tree-sitter";
    };

    // A file's declarations from the bundled tags query, in source order.
    [[nodiscard]] std::vector<code_symbol> document_outline(std::filesystem::path const& path);

    // Project-wide symbol search backed by the cached symbol index.
    [[nodiscard]] std::vector<code_symbol>
    workspace_symbols(std::filesystem::path const& root, std::string_view query, std::size_t limit = 0);

    // Declaration sites for `name`.
    [[nodiscard]] std::vector<code_location> definitions(std::string_view name, std::filesystem::path const& root);

    // The identifier token containing (or immediately before) `byte_offset`.
    [[nodiscard]] std::string_view identifier_at(std::string_view text, std::size_t byte_offset) noexcept;

    // Exact identifier occurrences in indexed project files.
    [[nodiscard]] std::vector<code_location>
    references(std::string_view name, std::filesystem::path const& root, bool include_declaration = false);

    // The enclosing symbol at a byte offset, or the declaration of the
    // identifier under the cursor when no enclosing range is indexed.
    [[nodiscard]] std::optional<code_symbol>
    hover_at(std::filesystem::path const& path, std::size_t byte_offset, std::filesystem::path const& root);

    // The indexed declaration of `name`, for `--symbol NAME` hover.
    [[nodiscard]] std::optional<code_symbol> hover_symbol(std::string_view name, std::filesystem::path const& root);

    // Tree-sitter ERROR/MISSING nodes for one file.
    [[nodiscard]] std::vector<code_diagnostic> syntax_diagnostics(std::filesystem::path const& path);

    // The same diagnostics for already-loaded content, without touching disk.
    [[nodiscard]] std::vector<code_diagnostic>
    syntax_diagnostics(std::string_view path, std::string_view content);

    // Diagnostics introduced by replacing `before` with `after`. Empty when the
    // language is unsupported or the edit does not increase the error count, so
    // edits to an already-invalid file are not blocked unnecessarily.
    [[nodiscard]] std::vector<code_diagnostic>
    introduced_syntax_errors(std::string_view path, std::string_view before, std::string_view after);

    // Compact `path:line:column: message` rendering, capped at `limit` entries.
    [[nodiscard]] std::string format_syntax_diagnostics(std::span<code_diagnostic const> diagnostics,
                                                        std::size_t                    limit = 10);

} // namespace dana::toolkit
