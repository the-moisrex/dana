#pragma once

// A tiny case-insensitive subsequence matcher for the command palette. It is
// deliberately local to `tui/`: the palette must not pull in the repository
// path ranker just to filter a dozen labels.

#include <string_view>

namespace dana::tui {

    struct [[nodiscard]] fuzzy_result {
        bool matched = false;
        int  score   = 0;
    };

    [[nodiscard]] fuzzy_result fuzzy_match(std::string_view haystack, std::string_view needle);

} // namespace dana::tui
