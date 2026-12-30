#ifndef DANA_SYNTAX_PARSER_HPP
#define DANA_SYNTAX_PARSER_HPP

// Reusable tree-sitter document wrapper for tools: parse a buffer with a
// bundled grammar and run tree-sitter queries over it. Tree-sitter's C types
// stay behind the pimpl so callers only see integer ids, offsets and points.
//
// The public structs are trivially copyable and allocation-free. Capture names,
// node type names and field names are resolved through the owning query or
// document on demand.

#include "language.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace dana::syntax {

    enum class [[nodiscard]] query_kind : std::uint8_t {
        highlights,
        tags,
    };

    enum class [[nodiscard]] capture_flag : std::uint8_t {
        named     = 1U << 0U,
        missing   = 1U << 1U,
        extra     = 1U << 2U,
        error     = 1U << 3U,
        has_error = 1U << 4U,
        has_field = 1U << 5U,
    };

    // NOLINTBEGIN(misc-non-private-member-variables-in-classes) — plain aggregate.
    struct [[nodiscard]] point {
        std::uint32_t row    = 0;
        std::uint32_t column = 0;
    };

    struct [[nodiscard]] query_capture {
        std::uint32_t capture_id   = 0;
        std::uint32_t match_id     = 0;
        std::uint32_t begin        = 0;
        std::uint32_t end          = 0;
        std::uint32_t parent_begin = 0;
        std::uint32_t parent_end   = 0;
        std::uint16_t node_type    = 0;
        std::uint16_t field_id     = 0;
        std::uint16_t parent_type  = 0;
        std::uint8_t  flags        = 0;
        point         start;
        point         end_point;

        [[nodiscard]] constexpr bool has(capture_flag flag) const noexcept {
            return (flags & static_cast<std::uint8_t>(flag)) != 0U;
        }
    };

    struct [[nodiscard]] syntax_error {
        std::uint32_t    begin = 0;
        std::uint32_t    end   = 0;
        point            start;
        point            end_point;
        std::string_view node_type;
        bool             missing = false;
    };

    // NOLINTEND(misc-non-private-member-variables-in-classes)

    class [[nodiscard]] query {
      public:
        query(query const&)            = delete;
        query& operator=(query const&) = delete;
        query(query&& other) noexcept;
        query& operator=(query&& other) noexcept;
        ~query();

        [[nodiscard]] bool                         valid() const noexcept;
        [[nodiscard]] std::uint32_t                capture_count() const noexcept;
        [[nodiscard]] std::string_view             capture_name(std::uint32_t capture) const noexcept;
        [[nodiscard]] std::optional<std::uint32_t> capture_id(std::string_view name) const noexcept;

      private:
        class impl;
        explicit query(std::unique_ptr<impl> state) noexcept;
        std::unique_ptr<impl> state_;

        friend class document;
    };

    class [[nodiscard]] document {
      public:
        // Non-owning: the caller must keep `text` alive for the document's
        // lifetime and for every string_view returned from it.
        static std::optional<document> parse(std::string_view language, std::string_view text);
        // Owning: moves `text` into the document, no copy.
        static std::optional<document> parse_owned(std::string_view language, std::string text);

        document(document const&)            = delete;
        document& operator=(document const&) = delete;
        document(document&& other) noexcept;
        document& operator=(document&& other) noexcept;
        ~document();

        [[nodiscard]] language_id      language() const noexcept;
        [[nodiscard]] std::string_view language_name() const noexcept;
        [[nodiscard]] std::string_view text() const noexcept;
        [[nodiscard]] bool             has_error() const noexcept;

        // Reparse `text` using the current tree as the old tree. The returned
        // document is non-owning unless update_owned is used.
        [[nodiscard]] std::optional<document> update(std::string_view text) const;
        [[nodiscard]] std::optional<document> update_owned(std::string text) const;

        // Compile an arbitrary query for this document's language.
        [[nodiscard]] std::optional<query> compile_query(std::string_view source) const;
        // Cached per-thread compiled query for the bundled highlights/tags
        // source. Returns nullptr when the language has no such query.
        [[nodiscard]] query const* bundled_query(query_kind kind) const;

        // Visit every capture in match order. `visit` is called once per
        // capture; capture names live in `compiled`.
        void for_each_capture(query const& compiled, std::function_ref<void(query_capture const&)> visit) const;

        // Visit every tree-sitter ERROR and MISSING node in source order. The
        // callback receives a view of the node type valid for the document's
        // lifetime; no strings are allocated.
        void for_each_error(std::function_ref<void(syntax_error const&)> visit) const;

        // Resolve node type / field names to and from tree-sitter's per-language
        // integer ids without allocating.
        [[nodiscard]] std::optional<std::uint16_t> type_id(std::string_view name) const noexcept;
        [[nodiscard]] std::string_view             type_name(std::uint16_t type) const noexcept;
        [[nodiscard]] std::optional<std::uint16_t> field_id(std::string_view name) const noexcept;
        [[nodiscard]] std::string_view             field_name(std::uint16_t field) const noexcept;

      private:
        class impl;
        explicit document(std::unique_ptr<impl> state) noexcept;
        static std::optional<query> compile_query_impl(language_id language, std::string_view source);
        std::unique_ptr<impl>       state_;
    };

} // namespace dana::syntax

#endif // DANA_SYNTAX_PARSER_HPP
