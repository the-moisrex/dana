// Offline session-title manager: tokenizer, truncation, humanization and the
// per-tool title callbacks.
#include "../../agents/naming.hpp"
#include "../../runtime/facts.hpp"
#include "../../runtime/title.hpp"

#include <cstdio>
#include <print>
#include <string>
#include <string_view>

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

    void test_tokenize() {
        auto const tokens = tokenize_chain(R"(a "b c" 'd e' "f\ g")");
        check(tokens.size() == 4, "tokenize_chain keeps quoted values together");
        if (tokens.size() == 4) {
            check_eq(tokens[0], "a", "plain token");
            check_eq(tokens[1], "b c", "double-quoted token");
            check_eq(tokens[2], "d e", "single-quoted token");
            check_eq(tokens[3], "f g", "escaped token");
        }
    }

    void test_truncate() {
        check_eq(truncate_title("  hello   world  "), "hello world", "truncate collapses whitespace");
        check_eq(truncate_title("one two three", 8), "one two…", "truncate cuts at a word boundary");
        check_eq(truncate_title("abcdefghij", 4), "abcd…", "truncate hard-cuts a long word");
    }

    void test_humanize() {
        check_eq(humanize_tool_name(".git.diff"), "Git diff", "humanize dotted name");
        check_eq(humanize_tool_name("chat.gap"), "Chat gap", "humanize chat name");
        check_eq(humanize_tool_name("ai.reply"), "AI reply", "humanize AI name");
    }

    void test_offline_titles() {
        agents::register_agent_prompts();

        check_eq(offline_title("fix the bug"), "fix the bug", "bare prose stays prose");
        check_eq(offline_title("  .chat   explain the thing  "),
                 "explain the thing",
                 "unknown leading chat falls back");
        check_eq(offline_title(".note \"hello world\""), "hello world", "explicit note wins");
        check_eq(offline_title(".commit +apply-all .chat.gap"), "Commit changes", "commit callback sees flags");
        check_eq(offline_title(".commit --prompt-only .chat.gap"), "Write commit message", "commit prompt-only title");
        check_eq(offline_title(".verify .chat.gap"), "Verify changes", "verify fallback title");
        check_eq(offline_title(".verify src/main.cpp .chat.gap"), "Verify main.cpp", "verify names the operand");
        check_eq(offline_title(".read src/main.cpp .chat.gap"), "Read main.cpp", "read names the file");
        check_eq(offline_title(".edit src/a.cpp --old x --new y .chat.gap"), "Edit a.cpp", "edit names the file");
        check_eq(offline_title(".run --head 10 make test .chat.gap"), "Run make", "run skips flag values");
        check_eq(offline_title(".symbol foo .verify .chat.gap"), "Verify changes", "verify without prior facts");

        facts prior;
        prior.set(fact_keys::symbol_names, "Widget\nGadget\n");
        check_eq(offline_title(".verify .chat.gap", {}, prior), "Verify Widget", "verify uses prior symbols");
        check_eq(offline_title(".symbol .chat.gap", {}, prior), "Inspect Widget", "symbol uses prior symbols");

        check_eq(offline_title(".cat src/main.cpp .chat.gap"), "Cat main.cpp", "cat names the file");
        check_eq(offline_title(".files.grep TODO .chat.gap"), "Search files TODO", "files.grep names the query");
        check_eq(offline_title(".read.grep TODO .chat.gap"), "Read matches TODO", "read.grep names the query");
        check_eq(offline_title(".glob '*.cpp' .chat.gap"), "Glob *.cpp", "glob names the pattern");
        check_eq(offline_title(".git.diff src/a.cpp .chat.gap"), "Git diff a.cpp", "git.diff names the file");
        check_eq(offline_title(".git-dirty --diff .chat.gap"), "Git diff", "git-dirty names the mode");
        check_eq(offline_title(".lsp.definition --symbol Widget .chat.gap"),
                 "LSP definition Widget",
                 "lsp.definition names the symbol");
        check_eq(offline_title(".lsp.hover src/a.cpp:1:2 .chat.gap"),
                 "LSP hover a.cpp:1:2",
                 "lsp.hover names the file position");
        check_eq(offline_title(".lsp.request textDocument/hover .chat.gap"),
                 "LSP request textDocument/hover",
                 "lsp.request names the method");
        check_eq(offline_title(".nolint src/a.cpp --line 3 .chat.gap"), "Nolint a.cpp", "nolint names the file");
        check_eq(offline_title(".man git .chat.gap"), "Man page git", "man names the page");
        check_eq(offline_title(".cppman vector .chat.gap"), "C++ docs vector", "cppman names the component");
        check_eq(offline_title(".history.find mutex .chat.gap"),
                 "History search mutex",
                 "history.find names the query");
        check_eq(offline_title(".stash my-snap .chat.gap"), "Stash my-snap", "stash names the snapshot");
        check_eq(offline_title(".stashed my-snap .chat.gap"), "Restore my-snap", "stashed names the snapshot");
        check_eq(offline_title(".session.show abc .chat.gap"), "Show session abc", "session.show names the id");
        check_eq(offline_title(".skill docker .chat.gap"), "Skill docker", "skill names the skill");
        check_eq(offline_title(".compress src/a.cpp .chat.gap"), "Compress a.cpp", "compress names the file");
        check_eq(offline_title(".expect table:symbol .chat.gap"), "Expect table:symbol", "expect names the selector");
        check_eq(offline_title(".extract table:symbol .chat.gap"),
                 "Extract table:symbol",
                 "extract names the selector");
        check_eq(offline_title(".gh.issue 42 .chat.gap"), "Issue #42", "gh.issue names the issue");
        check_eq(offline_title(".gdb src/a.cpp .chat.gap"), "Debug a.cpp", "gdb names the file");
        check_eq(offline_title(".save .chat.gap"), "Save context", "save has a title");
    }

} // namespace

int main() {
    test_tokenize();
    test_truncate();
    test_humanize();
    test_offline_titles();
    if (failures != 0) {
        std::println(stderr, "{} failure(s)", failures);
        return 1;
    }
    return 0;
}
