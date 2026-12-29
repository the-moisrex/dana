#ifndef DANA_SYNTAX_SYMBOLS_HPP
#define DANA_SYNTAX_SYMBOLS_HPP

// Symbol/outline extraction built on the bundled tree-sitter tags queries.
// Symbols store byte ranges into the document text and integer enums only, so
// iterating them does not allocate.

#include "parser.hpp"

#include <cstdint>
#include <functional>
#include <string_view>

namespace dana::syntax {

    enum class [[nodiscard]] symbol_kind : std::uint8_t {
        unknown,
        function,
        method,
        class_,
        struct_,
        enum_,
        namespace_,
        module,
        interface,
        type,
        variable,
        constant,
        macro,
        concept_,
    };

    // NOLINTBEGIN(misc-non-private-member-variables-in-classes) — plain aggregate.
    struct [[nodiscard]] symbol {
        std::uint32_t name_begin      = 0;
        std::uint32_t name_end        = 0;
        std::uint32_t signature_begin = 0;
        std::uint32_t signature_end   = 0;
        std::uint32_t start_byte      = 0;
        std::uint32_t end_byte        = 0;
        std::uint32_t start_line      = 0;
        std::uint32_t end_line        = 0;
        symbol_kind   kind            = symbol_kind::unknown;

        [[nodiscard]] std::string_view name(std::string_view text) const noexcept;
        [[nodiscard]] std::string_view signature(std::string_view text) const noexcept;
    };

    // NOLINTEND(misc-non-private-member-variables-in-classes)

    [[nodiscard]] symbol_kind      symbol_kind_for_capture(std::string_view capture) noexcept;
    [[nodiscard]] std::string_view symbol_kind_name(symbol_kind kind) noexcept;
    [[nodiscard]] symbol_kind      symbol_kind_from_name(std::string_view name) noexcept;

    // Visit declarations from the bundled tags query in source order. Languages
    // without a tags query simply yield nothing.
    void for_each_symbol(document const& doc, std::function_ref<void(symbol const&)> visit);

} // namespace dana::syntax

#endif // DANA_SYNTAX_SYMBOLS_HPP
