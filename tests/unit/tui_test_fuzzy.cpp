#include "../../tui/ui/fuzzy.hpp"

#include <print>

using namespace dana::tui;

namespace {

    int failures = 0;

    void check(bool condition, char const* what) {
        if (!condition) {
            std::println(stderr, "FAIL: {}", what);
            ++failures;
        }
    }

    void test_prefix_and_subsequence() {
        check(fuzzy_match("Model", "mod").matched, "case-insensitive prefix");
        check(fuzzy_match("New session", "ns").matched, "subsequence");
        check(fuzzy_match("Model", "xyz").matched == false, "non-match");
        check(fuzzy_match("Model", "").matched, "empty query matches");
    }

    void test_ranking() {
        auto const prefix = fuzzy_match("Model", "mod");
        auto const middle = fuzzy_match("New model", "mod");
        check(prefix.score > middle.score, "a prefix ranks above an interior match");
    }

} // namespace

int main() {
    test_prefix_and_subsequence();
    test_ranking();
    return failures == 0 ? 0 : 1;
}
