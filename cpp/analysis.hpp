#pragma once

#include "guidelines.hpp"
#include "snippet.hpp"

#include <cstddef>
#include <span>
#include <string>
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

    // Match the token catalog against every snippet block, resolve each rule key
    // against the index, and return direct hits before related ones.
    [[nodiscard]] std::vector<hit> analyze(index const& idx, std::span<snippet_block const> blocks);

} // namespace dana::cpp_core
