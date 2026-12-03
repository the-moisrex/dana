#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace dana::cpp_core {

    // One rule finding produced by a detector. `rule` is the guideline key
    // (`R.5`, `ES.71`, ...), `line` is 1-based relative to the analyzed block,
    // and `direct` marks a construct the rule is specifically about.
    struct [[nodiscard]] finding {
        std::string rule;
        std::size_t line = 0;
        std::string reason;
        bool        direct = false;
    };

    // Walk the libclang AST of `code` and report constructs a token stream cannot
    // see: loop shapes, declarations, class layout, casts, call targets, and so
    // on. Returns an empty vector when the build has no libclang or the snippet
    // cannot be parsed; the caller always keeps the token/structural findings.
    [[nodiscard]] std::vector<finding> analyze_ast(std::string_view code);

} // namespace dana::cpp_core
