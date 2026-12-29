#ifndef DANA_SYNTAX_PARSER_HPP
#define DANA_SYNTAX_PARSER_HPP

// Reusable tree-sitter document wrapper for tools: parse a buffer with a
// bundled grammar and run tree-sitter queries over it. Tree-sitter's C types
// stay behind the pimpl so callers only see byte-offset captures.

#include "language.hpp"

#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace dana::syntax {

    struct [[nodiscard]] query_capture {
        std::string name;
        std::size_t begin = 0;
        std::size_t end   = 0;
    };

    class [[nodiscard]] document {
      public:
        static std::optional<document> parse(std::string_view language, std::string_view text);

        document(document const&)            = delete;
        document& operator=(document const&) = delete;
        document(document&& other) noexcept;
        document& operator=(document&& other) noexcept;
        ~document();

        [[nodiscard]] std::string_view language() const noexcept;
        [[nodiscard]] std::string_view text() const noexcept;

        // Run a tree-sitter query (for example a bundled `highlights.scm` or
        // `tags.scm` source) and return every capture in match order.
        [[nodiscard]] std::vector<query_capture> query(std::string_view source) const;

      private:
        class impl;
        explicit document(std::unique_ptr<impl> state) noexcept;
        std::unique_ptr<impl> state_;
    };

} // namespace dana::syntax

#endif // DANA_SYNTAX_PARSER_HPP
