// The clang-tidy diagnostic parser that backs `.clang-tidy`'s filtering,
// summary, worklist and suppression modes. Everything here is pure text in /
// text out, so no compiler or build tree is needed.
#include "../../runtime/diagnostics.hpp"

#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

using namespace dana;

namespace {

    int failures = 0;

    void check(bool cond, char const* what) {
        if (!cond) {
            std::fprintf(stderr, "FAIL: %s\n", what);
            ++failures;
        }
    }

    void check_contains(std::string const& haystack, std::string_view needle, char const* what) {
        if (haystack.find(needle) == std::string::npos) {
            std::fprintf(stderr,
                         "FAIL: %s (missing '%s' in:\n%s)\n",
                         what,
                         std::string(needle).c_str(),
                         haystack.c_str());
            ++failures;
        }
    }

    void check_not_contains(std::string const& haystack, std::string_view needle, char const* what) {
        if (haystack.find(needle) != std::string::npos) {
            std::fprintf(stderr, "FAIL: %s (unexpected '%s')\n", what, std::string(needle).c_str());
            ++failures;
        }
    }

    std::string_view const sample =
      "/repo/ai/providers/grok.cpp:38:5: warning: 5 is a magic number [readability-magic-numbers]\n"
      "    int retries = 5;\n"
      "        ^\n"
      "/repo/core/strings.hpp:12:1: warning: use '= default' [modernize-use-equals-default]\n"
      "  Foo();\n"
      "/repo/ai/providers/grok.cpp:50:9: warning: the parameter is copied [performance-unnecessary-value-param]\n"
      "    Foo(const std::string s) {}\n"
      "/repo/ai/providers/grok.cpp:38:5: note: expanded from macro 'RETRIES'\n"
      "2 warnings generated.\n";

    void test_parse() {
        auto const parsed = diagnostics::parse(sample);
        check(parsed.diagnostics.size() == 4, "parse: diagnostic count");
        check(parsed.other.size() == 1, "parse: other-line count");

        auto const& first = parsed.diagnostics.front();
        check(first.path == "/repo/ai/providers/grok.cpp", "parse: path");
        check(first.line == 38 && first.col == 5, "parse: line/col");
        check(first.severity == "warning", "parse: severity");
        check(first.message == "5 is a magic number", "parse: message");
        check(first.check == "readability-magic-numbers", "parse: check");
        check_contains(first.text, "int retries = 5;", "parse: continuation kept");
        check_contains(first.text, "^", "parse: caret kept");

        check(parsed.diagnostics.back().severity == "note", "parse: note severity");
        check(parsed.diagnostics.back().check.empty(), "parse: note has no check");
    }

    void test_parse_warnings_as_errors() {
        auto const        parsed   = diagnostics::parse("x.cpp:1:2: error: boom [some-check,-warnings-as-errors]\n");
        std::string const expected = "some-check";
        check(parsed.diagnostics.size() == 1, "parse: was-errors count");
        check(parsed.diagnostics[0].check == expected, "parse: was-errors check name");
    }

    void test_matches_targets() {
        std::vector<std::string> const targets{"ai/providers/grok.cpp"};
        check(diagnostics::matches_targets("/repo/ai/providers/grok.cpp", targets), "match: absolute suffix");
        check(diagnostics::matches_targets("ai/providers/grok.cpp", targets), "match: exact relative");
        check(!diagnostics::matches_targets("/repo/core/strings.hpp", targets), "match: header excluded");
        check(!diagnostics::matches_targets("/repo/ai/providers/grok.hpp", targets), "match: extension differs");
        check(!diagnostics::matches_targets("/repo/ai/providers/other.cpp", targets), "match: different basename");
        // A relative target matches any root whose trailing components line up.
        check(diagnostics::matches_targets("/other/ai/providers/grok.cpp", targets),
              "match: suffix under another root");

        std::vector<std::string> const absolute{"/repo/ai/providers/grok.cpp"};
        check(diagnostics::matches_targets("/repo/ai/providers/grok.cpp", absolute), "match: absolute exact");
    }

    void test_filter_and_text() {
        auto const parsed = diagnostics::parse(sample);
        auto const kept   = diagnostics::filter_to_targets(parsed.diagnostics, {"ai/providers/grok.cpp"});
        check(kept.size() == 3, "filter: keeps cpp warnings and the note");

        auto const text = diagnostics::to_text(kept);
        check_contains(text, "readability-magic-numbers", "filter: keeps target warning");
        check_not_contains(text, "modernize-use-equals-default", "filter: drops header warning");
        check_not_contains(text, "2 warnings generated.", "filter: drops the summary line");
    }

    void test_summary() {
        auto const parsed  = diagnostics::parse(sample);
        auto const kept    = diagnostics::filter_to_targets(parsed.diagnostics, {"ai/providers/grok.cpp"});
        auto const summary = diagnostics::summarize(kept);

        check_contains(summary, "grok.cpp (2 diagnostics)", "summary: file+count (notes excluded)");
        check_contains(summary, "readability-magic-numbers x1", "summary: first check");
        check_contains(summary, "performance-unnecessary-value-param x1", "summary: second check");
    }

    void test_worklist() {
        auto const parsed = diagnostics::parse(sample);
        auto const kept   = diagnostics::filter_to_targets(parsed.diagnostics, {"ai/providers/grok.cpp"});
        auto const list   = diagnostics::to_worklist(kept);

        check_contains(list, "grok.cpp (2)", "worklist: file header");
        check_contains(list, "1. 38:5  readability-magic-numbers  5 is a magic number", "worklist: first entry");
        check_contains(list, "2. 50:9  performance-unnecessary-value-param", "worklist: second entry");
    }

    void test_diff() {
        auto const before =
          diagnostics::parse(
            "a.cpp:10:1: warning: same [check-a]\n"
            "a.cpp:20:2: warning: gone [check-b]\n")
            .diagnostics;
        auto const after =
          diagnostics::parse(
            "a.cpp:11:1: warning: same [check-a]\n"
            "a.cpp:30:5: warning: fresh [check-c]\n")
            .diagnostics;

        auto const change = diagnostics::diff(before, after);
        check(change.removed.size() == 1, "diff: one removed");
        check(change.added.size() == 1, "diff: one added");
        check(change.removed[0].check == "check-b", "diff: removed identity");
        check(change.added[0].check == "check-c", "diff: added identity");

        auto const text = diagnostics::format_change(change);
        check_contains(text, "1 fixed, 1 new.", "format: counts");
        check_contains(text, "a.cpp:20:2  check-b", "format: fixed location");
        check_contains(text, "fresh", "format: new message");

        auto const same = diagnostics::diff(before, before);
        check_contains(diagnostics::format_change(same), "No new or resolved diagnostics.", "format: no change");
    }

    void test_suppressions() {
        auto const parsed = diagnostics::parse(sample);
        auto const kept   = diagnostics::filter_to_targets(parsed.diagnostics, {"ai/providers/grok.cpp"});
        auto const sup    = diagnostics::to_suppressions(kept);

        check_contains(sup,
                       "// NOLINTBEGIN(performance-unnecessary-value-param, readability-magic-numbers)",
                       "suppress: file-level begin lists every check, sorted");
        check_contains(sup,
                       "// NOLINTEND(performance-unnecessary-value-param, readability-magic-numbers)",
                       "suppress: file-level end");
        check_contains(sup, "38: // NOLINT(readability-magic-numbers)", "suppress: per-line placement");
    }

} // namespace

int main() {
    test_parse();
    test_parse_warnings_as_errors();
    test_matches_targets();
    test_filter_and_text();
    test_summary();
    test_worklist();
    test_suppressions();
    test_diff();

    if (failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("test_diagnostics: all checks passed\n");
    return 0;
}
