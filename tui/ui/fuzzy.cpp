#include "fuzzy.hpp"

#include <cctype>
#include <cstdint>
#include <string_view>

namespace dana::tui {

    namespace {

        char fold(char value) {
            return static_cast<char>(std::tolower(static_cast<std::uint8_t>(value)));
        }

    } // namespace

    fuzzy_result fuzzy_match(std::string_view haystack, std::string_view needle) {
        if (needle.empty()) {
            return fuzzy_result{.matched = true, .score = 0};
        }

        std::size_t index          = 0;
        int         score          = 0;
        int         streak         = 0;
        bool        previous_match = false;

        for (std::size_t position = 0; position < haystack.size() && index < needle.size(); ++position) {
            if (fold(haystack[position]) != fold(needle[index])) {
                previous_match = false;
                continue;
            }

            score += 10;
            if (previous_match) {
                streak += 1;
                score  += streak * 4;
            } else {
                streak = 0;
            }
            if (position == 0 || haystack[position - 1] == ' ' || haystack[position - 1] == '-' ||
                haystack[position - 1] == '/')
            {
                score += 6;
            }
            previous_match = true;
            ++index;
        }

        if (index != needle.size()) {
            return fuzzy_result{.matched = false, .score = 0};
        }
        // Prefer shorter haystacks when the score ties.
        score -= static_cast<int>(haystack.size()) / 4;
        return fuzzy_result{.matched = true, .score = score};
    }

} // namespace dana::tui
