// Capability bits: composite algebra, string conversion/parsing, action
// mapping, and the minimum access declared by the callable tools.
#include "../../runtime/access.hpp"
#include "../../runtime/tool_registry.hpp"

#include <iostream>
#include <string_view>

namespace {

    int failures = 0;

    void check(bool condition, std::string_view what) {
        if (!condition) {
            std::cerr << "FAIL: " << what << '\n';
            ++failures;
        }
    }

    void test_composites() {
        using dana::access;
        using dana::access_for_action;
        using dana::covers;
        using dana::find_tool;
        using dana::has;
        using dana::parse_access;
        using dana::to_string;
        check(covers(access::cwd, access::read_dir | access::write_dir), "cwd covers its directory atoms");
        check(covers(access::repo, access::cwd), "repo includes cwd");
        check(covers(access::repo, access::read_repo | access::write_repo), "repo covers repo atoms");
        check(covers(access::worktree, access::repo), "worktree includes repo");
        check(covers(access::worktree, access::read_worktree | access::write_worktree),
              "worktree covers worktree atoms");
        check(covers(access::read,
                     access::read_dir | access::read_repo | access::read_worktree | access::read_external |
                       access::read_env),
              "read covers every read atom");
        check(covers(access::write,
                     access::write_dir | access::write_repo | access::write_worktree | access::write_external |
                       access::write_env),
              "write covers every write atom");
        check(!has(access::read, access::write_dir), "read has no write bits");
        check(!has(access::write, access::read_dir), "write has no read bits");
        check(!has(access::read, access::network_read), "read has no network bits");
        check(covers(access::all,
                     access::read_write | access::network | access::executable | access::subagent | access::question |
                       access::clipboard | access::mcp | access::lsp),
              "all covers every capability family");
    }

    void test_strings() {
        using dana::access;
        using dana::access_for_action;
        using dana::covers;
        using dana::find_tool;
        using dana::has;
        using dana::parse_access;
        using dana::to_string;
        check(to_string(access::none) == "none", "to_string none");
        check(to_string(access::read) == "read", "to_string read");
        check(to_string(access::write) == "write", "to_string write");
        check(to_string(access::read | access::write) == "read_write", "to_string read_write");
        check(to_string(access::read_dir | access::executable) == "read_dir|executable", "to_string mixed atoms");

        check(parse_access("read") == access::read, "parse read");
        check(parse_access("read|executable") == (access::read | access::executable), "parse pipe list");
        check(parse_access("write,network_read") == (access::write | access::network_read), "parse comma list");
        check(parse_access("worktree") == access::worktree, "parse worktree");
        check(!parse_access("bogus").has_value(), "parse rejects unknown");
        check(!parse_access("").has_value(), "parse rejects empty");
    }

    void test_action_mapping() {
        using dana::access;
        using dana::access_for_action;
        using dana::covers;
        using dana::find_tool;
        using dana::has;
        using dana::parse_access;
        using dana::to_string;
        check(access_for_action("read") == access::read, "action read");
        check(access_for_action("grep") == access::read, "action grep");
        check(access_for_action("edit") == access::write, "action edit");
        check(access_for_action("write") == access::write, "action write");
        check(access_for_action("shell") == access::executable, "action shell");
        check(access_for_action("webfetch") == access::network_read, "action webfetch");
        check(access_for_action("external_directory") == access::external, "action external_directory");
        check(access_for_action("subagent") == access::subagent, "action subagent");
        check(access_for_action("question") == access::question, "action question");
        check(access_for_action("clipboard") == access::clipboard_read, "action clipboard");
        check(access_for_action("c.c") == access::clipboard_write, "action c.c");
        check(access_for_action("lsp.hover") == access::lsp, "action lsp.hover");
        check(access_for_action("network_read") == access::network_read, "action capability name");
        check(access_for_action("mystery") == access::none, "action unknown");
    }

    void test_tool_requirements() {
        using dana::access;
        using dana::access_for_action;
        using dana::covers;
        using dana::find_tool;
        using dana::has;
        using dana::parse_access;
        using dana::to_string;
        auto const required = [](std::string_view name) {
            auto const* desc = find_tool(name);
            return desc == nullptr ? access::all : desc->required;
        };
        check(required("read") == access::read, "read requires read");
        check(required("files") == access::read, "files requires read");
        check(required("grep") == access::read, "grep requires read");
        check(required("glob") == access::read, "glob requires read");
        check(required("edit") == access::write, "edit requires write");
        check(required("write") == access::write, "write requires write");
        check(required("patch") == access::write, "patch requires write");
        check(required("nolint") == access::write, "nolint requires write");
        check(required("cli") == access::executable, "cli requires executable");
        check(required("run") == (access::executable | access::write), "run requires executable and write");
        check(required("clang-tidy") == access::executable, "clang-tidy requires executable");
        check(required("question") == access::question, "question requires question");
        check(required("subagent") == access::subagent, "subagent requires subagent");
        check(required("todowrite") == access::todo, "todowrite requires todo");
        check(required("clipboard") == access::clipboard_read, "clipboard requires clipboard_read");
        check(required("c.c") == access::clipboard_write, "c.c requires clipboard_write");
        check(required("lsp.hover") == access::lsp, "lsp.hover requires lsp");
    }

} // namespace

int main() {
    test_composites();
    test_strings();
    test_action_mapping();
    test_tool_requirements();

    if (failures != 0) {
        std::cerr << failures << " access test(s) failed\n";
        return 1;
    }
    std::cout << "access tests passed\n";
    return 0;
}
