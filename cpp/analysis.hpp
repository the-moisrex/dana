#pragma once

#include "guidelines.hpp"
#include "snippet.hpp"

#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace dana::cpp_core {

    struct [[nodiscard]] evidence {
        std::string label;
        std::size_t line = 0;
        std::string reason;
    };

    struct [[nodiscard]] hit {
        section const*        rule   = nullptr;
        bool                  direct = false;
        std::vector<evidence> items;
    };

    // Match the token catalog, structural checks, and libclang AST detectors
    // against every snippet block, resolve each rule key against the index, and
    // return direct hits before related ones. `exhaustive` adds one related hit
    // for every rule in a category the snippet exercises, so every guideline has
    // at least one detection path.
    [[nodiscard]] std::vector<hit>
    analyze(index const& idx, std::span<snippet_block const> blocks, bool exhaustive = false);

    // Rules with a dedicated token/structural/AST detector. Used by `--coverage`
    // and by the exhaustive fallback to avoid duplicating a precise finding.
    [[nodiscard]] std::unordered_set<std::string> specific_rule_keys();

    // True when a rule title names a code construct in backticks, so the title
    // fallback can match it without a dedicated detector.
    [[nodiscard]] bool title_has_code(section const& row);

} // namespace dana::cpp_core
