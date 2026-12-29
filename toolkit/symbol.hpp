#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace dana::toolkit {

    // Where a symbol was found: a path (repository-relative when the caller works
    // from a repository) and the 1-based line of its declaration.
    struct [[nodiscard]] symbol_location {
        std::string path;
        std::size_t line = 0;
    };

    // One file's contribution to an expansion: the declaration source and the
    // line it starts at, so the caller can number it correctly.
    struct [[nodiscard]] expansion_part {
        symbol_location location;
        std::string     text;
    };

    // Every file that contributed to an expansion, each with its own block.
    struct [[nodiscard]] expansion {
        std::vector<expansion_part> parts;
    };

    enum class [[nodiscard]] symbol_engine : std::uint8_t {
        auto_,
        tree_sitter,
        clang,
    };

    struct [[nodiscard]] symbol_options {
        std::filesystem::path           root;
        std::vector<std::string>        files;
        std::vector<std::string>        include_dirs;
        std::optional<std::string_view> language; // "c" or "c++" for the clang engine
        bool                            c_as_cxx = false;
        bool                            cxx_as_c = false;
        bool                            verbose  = false;
        unsigned                        jobs     = 4;
        symbol_engine                   engine   = symbol_engine::auto_;
    };

    // Expand a symbol into its declaration/definition source. The default path
    // resolves the declaration through the multi-language symbol index and slices
    // the exact source range, so it works offline for every indexed language.
    // The optional clang engine keeps the C/C++ AST-print behavior.
    [[nodiscard]] expansion expand_symbol(std::string_view function, symbol_options const& options = {});

} // namespace dana::toolkit
