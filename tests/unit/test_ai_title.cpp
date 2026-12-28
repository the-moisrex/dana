// AI-generated session titles: answer sanitizing and failure handling.
#include "../../ai/title.hpp"

#include <cstdio>
#include <print>
#include <string_view>

using namespace dana::ai;

namespace {

    int failures = 0;

    void check_eq(std::string_view got, std::string_view want, char const* what) {
        if (got != want) {
            std::println(
              stderr,
              "FAIL: {}\n  got:  [{:.{}}]\n  want: [{:.{}}]",
              what,
              got.data(),
              static_cast<int>(got.size()),
              want.data(),
              static_cast<int>(want.size()));
            ++failures;
        }
    }

    void test_parse_answer() {
        check_eq(parse_title_answer("Fix session titles."), "Fix session titles", "drops trailing period");
        check_eq(parse_title_answer("Title: \"Fix session titles\""), "Fix session titles", "drops label and quotes");
        check_eq(parse_title_answer("# Fix session titles\n\nMore detail"),
                 "Fix session titles",
                 "uses first heading line");
        check_eq(parse_title_answer("\n\n  Fix   titles  \n"), "Fix titles", "collapses whitespace");
        check_eq(parse_title_answer("   "), "", "empty answer gives empty title");
    }

    void test_unknown_provider() {
        check_eq(generate_title("definitely-not-a-provider", "", "User request:\nfix the bug"),
                 "",
                 "unknown provider fails quietly");
        check_eq(generate_title("", "", "User request:\nfix the bug"), "", "empty provider fails quietly");
        check_eq(generate_title("gap-api", "", ""), "", "empty context fails quietly");
    }

} // namespace

int main() {
    test_parse_answer();
    test_unknown_provider();
    if (failures != 0) {
        std::println(stderr, "{} failure(s)", failures);
        return 1;
    }
    return 0;
}
