#ifndef DANA_SYNTAX_REGISTRY_HPP
#define DANA_SYNTAX_REGISTRY_HPP

// Internal bridge between the language registry, the highlighter and the
// parser wrapper. Not part of the public syntax API.

#include "language.hpp"

#include <string_view>
#include <tree_sitter/api.h>

namespace dana::syntax::detail {

    struct [[nodiscard]] language_entry {
        std::string_view name;
        TSLanguage const* (*grammar)();
        char const* query;
    };

    // Look up a canonical language name. Returns nullptr for unknown names.
    [[nodiscard]] language_entry const* find_language(std::string_view canonical);

} // namespace dana::syntax::detail

#endif // DANA_SYNTAX_REGISTRY_HPP
