#include "../../core/strings.hpp"

#include <cstdio>
#include <print>
#include <string>
#include <string_view>
#include <vector>

using namespace dana;

namespace {

    int failures = 0;

    void check(bool cond, char const* what) {
        if (!cond) {
            std::println(stderr, "FAIL: {}", what);
            ++failures;
        }
    }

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

    void test_strip_newlines() {
        check_eq(text::strip_newlines("\n\nhi\n\n"), "hi", "strip_newlines drops both edges");
        check_eq(text::strip_newlines("  hi  \n"), "  hi  ", "strip_newlines keeps spaces and tabs");
        check_eq(text::strip_newlines("\n\n"), "", "strip_newlines of all newlines is empty");
        check_eq(text::strip_newlines("a\n\nb"), "a\n\nb", "strip_newlines keeps an interior blank line");
        check_eq(text::strip_newlines(""), "", "strip_newlines of empty is empty");
    }

    void test_append_block() {
        std::string out;
        check(!text::append_block(out, "\n\n"), "append_block skips an empty block");
        check(out.empty(), "append_block left the buffer empty");

        check(text::append_block(out, "\n\nalpha\n\n"), "append_block adds a block");
        check_eq(out, "alpha\n", "append_block trims and terminates");

        check(text::append_block(out, "beta"), "append_block adds a second block");
        check_eq(out, "alpha\n\nbeta\n", "append_block separates with exactly one blank line");

        // An empty block never opens a separator, so a later block stays adjacent.
        check(!text::append_block(out, "\n\n"), "append_block skips another empty block");
        check_eq(out, "alpha\n\nbeta\n", "append_block kept the buffer unchanged");
    }

    void test_trim_and_space() {
        check_eq(text::trim_view(" \t\nhi\r\n "), "hi", "trim_view drops ASCII whitespace");
        check_eq(text::trim(" \t\nhi\r\n "), "hi", "trim drops ASCII whitespace");
        check_eq(text::lstrip(" \t hi "), "hi ", "lstrip drops leading whitespace");
        check_eq(text::rstrip_whitespace(" hi \t\n"), " hi", "rstrip_whitespace drops trailing whitespace");
        check_eq(text::trim(" \t\n"), "", "trim of whitespace is empty");
        check(text::is_space('\n'), "is_space accepts newline");
        check(!text::is_space('x'), "is_space rejects a letter");
        check(text::is_hspace('\t'), "is_hspace accepts tab");
        check(!text::is_hspace('\n'), "is_hspace rejects newline");
        check_eq(text::rstrip_cr("line\r"), "line", "rstrip_cr drops one carriage return");
        check_eq(text::rstrip_cr("line\r\r"), "line\r", "rstrip_cr drops only the last carriage return");
        check_eq(text::trim_lines("  a  \n\tb\t\n\n"), "a\nb", "trim_lines trims each line and trailing newlines");
    }

    void test_lower_replace_join() {
        check_eq(text::lower("AbC"), "abc", "lower folds ASCII letters");
        check_eq(text::replace_all("a-b-a", "a", "x"), "x-b-x", "replace_all replaces every occurrence");
        check_eq(text::replace_all("abc", "", "x"), "abc", "replace_all ignores an empty needle");
        std::vector<std::string> const parts{"a", "b", "c"};
        std::vector<std::string> const empty;
        check_eq(text::join(parts, ", "), "a, b, c", "join separates every element");
        check_eq(text::join(empty, ", "), "", "join of nothing is empty");
        check_eq(text::join_lines(parts), "a\nb\nc\n", "join_lines adds a newline after every element");

        auto const commas = text::split_commas(" a, ,b , c ");
        check(commas.size() == 3 && commas.at(0) == "a" && commas.at(1) == "b" && commas.at(2) == "c",
              "split_commas trims and skips empty entries");
        check(text::is_digit('5'), "is_digit accepts a digit");
        check(!text::is_digit('a'), "is_digit rejects a letter");
    }

    void test_strip_trailing_newlines_view() {
        check_eq(text::strip_trailing_newlines_view("a\n\n"), "a", "strip_trailing_newlines_view drops newlines");
        check_eq(text::strip_trailing_newlines("a\n\n"), "a", "strip_trailing_newlines drops newlines");
    }

    void test_extract_fenced_block() {
        check_eq(text::extract_fenced_block("```text\nfeat: x\n\nbody\n```\n"),
                 "feat: x\n\nbody",
                 "extract_fenced_block drops a text fence");
        check_eq(text::extract_fenced_block("Here you go:\n\n```\nfix: y\n```\n\nDone.\n"),
                 "fix: y",
                 "extract_fenced_block drops surrounding prose");
        check_eq(text::extract_fenced_block("~~~\nchore: z\n~~~"),
                 "chore: z",
                 "extract_fenced_block accepts tilde fences");
        check_eq(text::extract_fenced_block("feat: plain\n\nbody\n"),
                 "feat: plain\n\nbody",
                 "extract_fenced_block leaves unfenced text alone");
        check_eq(text::extract_fenced_block("```text\nfeat: open\n"),
                 "feat: open",
                 "extract_fenced_block uses the rest when the fence is unterminated");
    }

} // namespace

int main() {
    test_strip_newlines();
    test_trim_and_space();
    test_lower_replace_join();
    test_strip_trailing_newlines_view();
    test_append_block();
    test_extract_fenced_block();
    if (failures == 0) {
        std::println("all string tests passed");
        return 0;
    }
    return 1;
}
