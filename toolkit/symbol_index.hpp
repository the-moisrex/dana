#pragma once

#include "../core/strings.hpp"
#include "../syntax/language.hpp"
#include "../syntax/symbols.hpp"

#include <cstddef>
#include <filesystem>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <vector>

namespace dana::toolkit {

    // One declaration discovered by the tree-sitter-backed scanner or tags
    // query. Paths are repository-relative whenever the index was built from a
    // repository.
    struct [[nodiscard]] symbol_entry {
        std::string         name;
        std::string         path;
        std::size_t         line       = 0; // 1-based declaration line
        std::size_t         column     = 0; // 1-based declaration column
        std::size_t         end_line   = 0; // 1-based closing `}`/`;` (0 when unknown)
        std::size_t         end_column = 0; // 1-based exclusive end column of the name
        syntax::symbol_kind kind       = syntax::symbol_kind::unknown;
        syntax::language_id language   = syntax::language_id::none;
        std::string         signature;
        // Fully-qualified name (`dana::file_scope::seen`), or empty when it is
        // the same as `name` (top-level declarations).
        std::string qualified_name;
    };

    struct [[nodiscard]] reference_location {
        std::string path;
        std::size_t line       = 0;
        std::size_t column     = 0;
        std::size_t end_line   = 0;
        std::size_t end_column = 0;
    };

    struct [[nodiscard]] dependency_options {
        bool        transitive  = false;
        std::size_t max_symbols = 32;
        std::size_t max_depth   = 8;
    };

    // The project's multi-language symbol index. C/C++ uses the tree-sitter
    // scanner; other bundled languages use their embedded tags queries. ctags is
    // optional and disabled by default. The index is cached under
    // `$XDG_CACHE_HOME/prompt/symbols`; only files whose mtime/size changed are
    // rescanned, so repeated completions are cheap.
    [[nodiscard]] std::vector<symbol_entry> const& symbol_index(std::filesystem::path const& root);

    // Drop the in-process memo so the next `symbol_index` call revalidates the
    // on-disk cache. Only needed by long-lived callers (tests) that change files
    // between lookups; a normal prompt run builds the index once.
    void reset_symbol_index();

    [[nodiscard]] std::optional<symbol_entry> find_symbol(std::string_view name, std::filesystem::path const& root);

    // Every indexed declaration of `name` (overloads, a header declaration and its
    // source definition, ...). `name` may be unqualified (`seen`), qualified
    // (`file_scope::seen`), or fully qualified (`dana::file_scope::seen`). Empty
    // when the name is unknown.
    [[nodiscard]] std::vector<symbol_entry> find_symbols(std::string_view name, std::filesystem::path const& root);

    // The unqualified leaf of a possibly qualified name: `a::b::c` -> `c`.
    [[nodiscard]] std::string_view symbol_leaf(std::string_view name) noexcept;

    // True when `entry` matches `name` as an unqualified name, an exact qualified
    // name, or a `::`-delimited suffix of its qualified name.
    [[nodiscard]] bool symbol_name_matches(symbol_entry const& entry, std::string_view name) noexcept;

    // Fuzzy symbol candidates for `.symbol <prefix>`, one `name<TAB>path:line` per
    // line. Names already present in `prior` are omitted.
    void complete_symbols(
      std::string_view             prefix,
      text::string_views           prior,
      std::filesystem::path const& root,
      std::ostream&                out);

    // Symbols referenced by `target`'s source range. The scan is heuristic: it
    // resolves identifiers in the range against the index, so it can over-include.
    [[nodiscard]] std::vector<symbol_entry>
    dependencies(symbol_entry const& target, std::filesystem::path const& root, dependency_options const& options = {});

    // Symbols whose source range contains a reference to `target`.
    [[nodiscard]] std::vector<symbol_entry>
    callers(symbol_entry const& target, std::filesystem::path const& root, dependency_options const& options = {});

    // Every exact identifier occurrence of `name` in indexed project files.
    // Comments and string literals are ignored. Declaration sites are omitted
    // unless `include_declaration` is true.
    [[nodiscard]] std::vector<reference_location>
    find_references(std::string_view name, std::filesystem::path const& root, bool include_declaration = false);

} // namespace dana::toolkit
