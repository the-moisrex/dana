#ifndef DANA_SYNTAX_REGISTRY_HPP
#define DANA_SYNTAX_REGISTRY_HPP

// Internal bridge between the language registry, the highlighter and the
// parser wrapper. Not part of the public syntax API.

#include "language.hpp"

#include <string_view>
#include <tree_sitter/api.h>

namespace dana::syntax::detail {

    struct [[nodiscard]] language_entry {
        language_id      id = language_id::none;
        std::string_view name;
        TSLanguage const* (*grammar)();
        char const* query = nullptr;
        char const* tags  = nullptr;
    };

    // Look up a language by id. Returns nullptr for unknown ids.
    [[nodiscard]] language_entry const* find_language(language_id language) noexcept;

} // namespace dana::syntax::detail

#endif // DANA_SYNTAX_REGISTRY_HPP
