// The semantic permission policy: wildcard matching, last-match-wins,
// deny > ask > allow across resources, and the override/fallback algebra.

#include "../../runtime/permission.hpp"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <nlohmann/json.hpp>
#include <string>
#include <string_view>
#include <unistd.h>
#include <vector>

namespace {

    int failures = 0;

    void check(bool condition, std::string_view what) {
        if (!condition) {
            std::cerr << "FAIL: " << what << '\n';
            ++failures;
        }
    }

    using dana::permission::effect;
    using dana::permission::policy;

    void test_wildcards() {
        check(dana::permission::wildcard_match("*", "anything"), "wildcard: star matches a run");
        check(dana::permission::wildcard_match("git *", "git status"), "wildcard: prefix");
        check(!dana::permission::wildcard_match("git *", "npm install"), "wildcard: prefix rejects");
        check(dana::permission::wildcard_match("**/*.cpp", "src/a/b.cpp", true), "wildcard: ** crosses /");
        check(dana::permission::wildcard_match("*.cpp", "src/a.cpp", true), "wildcard: * crosses /");
        check(dana::permission::wildcard_match("?.txt", "a.txt"), "wildcard: ? one char");
        check(dana::permission::wildcard_match("a?b", "a/b", true), "wildcard: ? crosses /");
    }

    void test_last_match_wins() {
        auto const subject = policy::from_rules({
          {.action = "read",        .resource = "*", .verdict = effect::allow},
          {.action = "read", .resource = "secret/*",  .verdict = effect::deny},
        });
        check(subject.evaluate("read", "src/a.cpp").verdict == effect::allow, "rules: earlier allow");
        check(subject.evaluate("read", "secret/key").verdict == effect::deny, "rules: later deny wins");
        check(subject.evaluate("read", "secret/key").matched, "rules: matched flag");
    }

    void test_default_asks() {
        auto const subject  = policy::from_rules({
          {.action = "read", .resource = "*", .verdict = effect::allow},
        });
        auto const decision = subject.evaluate("write", "a.cpp");
        check(decision.verdict == effect::ask, "rules: unmatched asks");
        check(!decision.matched, "rules: unmatched is not matched");
    }

    void test_deny_wins_across_resources() {
        auto const               subject = policy::from_rules({
          {.action = "read",      .resource = "src/*", .verdict = effect::allow},
          {.action = "read", .resource = "src/secret",  .verdict = effect::deny},
        });
        std::vector<std::string> resources{"src/a.cpp", "src/secret"};
        auto const               decision = subject.evaluate_all("read", resources);
        check(decision.verdict == effect::deny, "resources: deny beats allow");
    }

    void test_ask_beats_allow_across_resources() {
        auto const               subject = policy::from_rules({
          {.action = "read", .resource = "src/*", .verdict = effect::allow},
          {.action = "read", .resource = "ask/*",   .verdict = effect::ask},
        });
        std::vector<std::string> resources{"src/a.cpp", "ask/b.cpp"};
        auto const               decision = subject.evaluate_all("read", resources);
        check(decision.verdict == effect::ask, "resources: ask beats allow");
    }

    void test_override() {
        auto const base    = policy::from_rules({
          {.action = "read", .resource = "*", .verdict = effect::allow},
        });
        auto const next    = policy::from_rules({
          {.action = "read", .resource = "secret/*", .verdict = effect::deny},
        });
        auto const subject = policy::override_with(base, next);
        check(subject.evaluate("read", "src/a.cpp").verdict == effect::allow, "override: base when next misses");
        check(subject.evaluate("read", "secret/key").verdict == effect::deny, "override: next wins");
    }

    void test_fallback_only_settles_ask() {
        auto const base    = policy::from_rules({
          { .action = "read", .resource = "*", .verdict = effect::allow},
          {.action = "write", .resource = "*",   .verdict = effect::ask},
          {.action = "shell", .resource = "*",  .verdict = effect::deny},
        });
        auto const grants  = policy::from_rules({
          {.action = "write", .resource = "*", .verdict = effect::allow},
          {.action = "shell", .resource = "*", .verdict = effect::allow},
        });
        auto const subject = policy::fallback(base, grants);
        check(subject.evaluate("read", "a").verdict == effect::allow, "fallback: allow untouched");
        check(subject.evaluate("write", "a").verdict == effect::allow, "fallback: settles ask");
        check(subject.evaluate("shell", "ls").verdict == effect::deny, "fallback: cannot widen deny");
    }

    void test_assert_request() {
        auto const subject = policy::from_rules({
          { .action = "read", .resource = "*", .verdict = effect::allow},
          {.action = "write", .resource = "*",   .verdict = effect::ask},
        });

        dana::permission::request read_req;
        read_req.action    = "read";
        read_req.resources = {"a.cpp"};
        auto const read    = dana::permission::assert_request(subject, read_req, {});
        check(read.approved, "assert: allow approved without asking");

        dana::permission::request write_req;
        write_req.action    = "write";
        write_req.resources = {"a.cpp"};
        auto const rejected = dana::permission::assert_request(subject, write_req, {});
        check(!rejected.approved, "assert: ask without a channel rejects");

        auto const yes = dana::permission::assert_request(subject, write_req, {}, true);
        check(yes.approved, "assert: yes approves an ask");
    }

    void test_resources_for() {
        auto const shell = dana::permission::resources_for(
          "shell",
          {
            {"command", "git status"},
        });
        check(shell.size() == 1 && shell.front() == "git status", "resources: shell command");

        auto const read = dana::permission::resources_for(
          "read",
          {
            {"path", "src/a.cpp"},
        });
        check(read.size() == 1 && read.front() == "src/a.cpp", "resources: read path");

        auto const unknown = dana::permission::resources_for("mystery", nlohmann::json::object());
        check(unknown.size() == 1 && unknown.front() == "mystery", "resources: fallback to tool name");
    }

    void test_action_for() {
        check(dana::permission::action_for("cli", "shell") == "shell", "action: declared wins");
        check(dana::permission::action_for("read", "") == "read", "action: tool name fallback");
    }

    void test_universal_patterns() {
        check(dana::permission::wildcard_match("**", "src/a/b.cpp", true), "universal: **");
        check(dana::permission::wildcard_match("* *", "anything at all", true), "universal: * *");
        check(dana::permission::wildcard_match(" * ", "anything", true), "universal: spaced star");
        check(dana::permission::wildcard_match("*.cpp", "src/a.cpp", true),
              "universal: mixed uses the wildcard engine");
    }

    void test_empty_resources_allow() {
        auto const subject  = policy::from_rules({
          {.action = "read", .resource = "*", .verdict = effect::deny},
        });
        auto const decision = subject.evaluate_all("read", {});
        check(decision.verdict == effect::allow, "empty resources: allow");
    }

    void test_resources_for_tools() {
        auto const grep = dana::permission::resources_for(
          "grep",
          {
            {"pattern", "TODO"},
            {   "path",  "src"},
        });
        check(grep.size() == 1 && grep.front() == "TODO", "resources: grep pattern wins over path");

        auto const glob = dana::permission::resources_for(
          "glob",
          {
            {"pattern", "**/*.cpp"},
        });
        check(glob.size() == 1 && glob.front() == "**/*.cpp", "resources: glob pattern");

        auto const subagent = dana::permission::resources_for(
          "subagent",
          {
            {"agent",     "explore"},
            { "task", "look around"},
        });
        check(subagent.size() == 1 && subagent.front() == "explore", "resources: subagent agent");

        auto const todo = dana::permission::resources_for("todo", nlohmann::json::object());
        check(todo.size() == 1 && todo.front() == "*", "resources: todo is universal");

        auto const question = dana::permission::resources_for("question", nlohmann::json::object());
        check(question.size() == 1 && question.front() == "*", "resources: question is universal");
    }

    void test_save_for() {
        auto const read = dana::permission::save_for(
          "read",
          {
            {"path", "src/a.cpp"},
        });
        check(read.size() == 1 && read.front() == "*", "save: read is universal");

        auto const grep = dana::permission::save_for(
          "grep",
          {
            {"pattern", "TODO"},
        });
        check(grep.size() == 1 && grep.front() == "*", "save: grep is universal");

        auto const subagent = dana::permission::save_for(
          "subagent",
          {
            {"agent", "explore"},
        });
        check(subagent.size() == 1 && subagent.front() == "explore", "save: subagent agent");

        auto const fetch = dana::permission::save_for(
          "webfetch",
          {
            {"url", "https://example.com/docs/page?q=1"},
        });
        check(fetch.size() == 2 && fetch.front() == "https://example.com" && fetch.back() == "https://example.com/*",
              "save: webfetch site origin");

        auto const shell = dana::permission::save_for(
          "shell",
          {
            {"command", "git status --short"},
        });
        check(shell.size() == 1 && shell.front() == "git status *", "save: shell prefix");

        auto const flags = dana::permission::save_for(
          "shell",
          {
            {"command", "rm -rf /"},
        });
        check(flags.size() == 1 && flags.front() == "rm *", "save: shell prefix skips flags");
    }

    void test_site() {
        auto const origin = dana::permission::site("https://example.com/a/b");
        check(origin.size() == 2 && origin.front() == "https://example.com", "site: origin");
        auto const credentials = dana::permission::site("https://user:pass@example.com/a");
        check(credentials.size() == 1 && credentials.front() == "https://user:pass@example.com/a",
              "site: credentials save the url");
        auto const plain = dana::permission::site("not a url");
        check(plain.size() == 1 && plain.front() == "not a url", "site: non-http unchanged");
    }

    void test_capability_rules() {
        using namespace dana;
        auto const subject = policy::from_rules({
          {       .action = "write", .resource = "*",  .verdict = effect::deny},
          {        .action = "read", .resource = "*", .verdict = effect::allow},
          {  .action = "executable", .resource = "*", .verdict = effect::allow},
          {.action = "network_read", .resource = "*", .verdict = effect::allow},
        });
        check(subject.evaluate("edit", "a.cpp").verdict == effect::deny, "capability rule: write matches edit");
        check(subject.evaluate("read", "a.cpp").verdict == effect::allow, "capability rule: read matches read");
        check(subject.evaluate("grep", "a.cpp").verdict == effect::allow, "capability rule: read matches grep");
        check(subject.evaluate("shell", "ls").verdict == effect::allow, "capability rule: executable matches shell");
        check(subject.evaluate("webfetch", "https://example.com").verdict == effect::allow,
              "capability rule: network_read matches webfetch");
        check(subject.evaluate("question", "*").verdict == effect::ask, "capability rule: unmatched asks");

        auto const external = policy::from_rules({
          {.action = "external_directory", .resource = "*", .verdict = effect::deny},
        });
        check(external.evaluate("edit", "a.cpp").verdict == effect::ask,
              "capability rule: external does not match edit");
        check(external.evaluate("read", "a.cpp").verdict == effect::ask,
              "capability rule: external does not match read");
        check(external.evaluate("external_directory", "/tmp/*").verdict == effect::deny,
              "capability rule: external matches external_directory");
    }

    void test_default_policy() {
        auto const subject = dana::permission::default_agent_policy();
        check(subject.evaluate("edit", "src/a.cpp").verdict == effect::allow, "default: edit allowed");
        check(subject.evaluate("shell", "rm -rf /").verdict == effect::allow, "default: shell allowed");
        check(subject.evaluate("subagent", "explore").verdict == effect::allow, "default: subagent allowed");
        check(subject.evaluate("read", ".env").verdict == effect::ask, "default: .env asks");
        check(subject.evaluate("read", "sub/.env").verdict == effect::ask, "default: nested .env asks");
        check(subject.evaluate("read", "/abs/path/.env").verdict == effect::ask, "default: absolute .env asks");
        check(subject.evaluate("read", ".env.example").verdict == effect::allow, "default: .env.example allows");
        check(subject.evaluate("external_directory", "/tmp/*").verdict == effect::ask, "default: external asks");
    }

    void test_load_rules() {
        auto const path =
          std::filesystem::temp_directory_path() / ("dana-permission-" + std::to_string(::getpid()) + ".json");
        {
            std::ofstream out(path);
            out << R"({"permissions":[{"action":"shell","resource":"git *","effect":"allow"},)"
                   R"({"action":"read","resource":"~/.ssh/*","effect":"deny"}]})";
        }
        std::string error;
        auto const  rules = dana::permission::load_rules(path, error);
        check(error.empty(), "config: no error");
        check(rules.size() == 2, "config: two rules");
        check(rules.size() == 2 && rules[0].action == "shell" && rules[0].resource == "git *" &&
                rules[0].verdict == effect::allow,
              "config: shell rule");
        check(rules.size() == 2 && rules[1].resource.starts_with('/'), "config: home expanded");
        std::filesystem::remove(path);

        {
            std::ofstream out(path);
            out << R"([{"action":"read","resource":"*","effect":"deny"}])";
        }
        error.clear();
        auto const array_rules = dana::permission::load_rules(path, error);
        check(error.empty() && array_rules.size() == 1 && array_rules.front().verdict == effect::deny,
              "config: top-level array");
        std::filesystem::remove(path);

        {
            std::ofstream out(path);
            out << R"([{"action":"read","resource":"*","effect":"maybe"}])";
        }
        error.clear();
        auto const bad = dana::permission::load_rules(path, error);
        check(!error.empty() && bad.empty(), "config: bad effect is an error");
        std::filesystem::remove(path);
    }

    void test_external_boundary() {
        auto const root = std::filesystem::path{"/home/user/project"};
        check(!dana::permission::external_boundary("src/a.cpp", root, root), "external: relative inside");
        check(!dana::permission::external_boundary("/home/user/project/a.cpp", root, root),
              "external: absolute inside");
        auto const outside = dana::permission::external_boundary("/home/user/other/a.cpp", root, root);
        check(outside.has_value() && outside->ends_with("/*"), "external: outside boundary");
        check(!dana::permission::external_boundary("https://example.com/x", root, root), "external: url skipped");
    }

    void test_external_boundaries_for_call() {
        auto const root  = std::filesystem::path{"/home/user/project"};
        auto const shell = dana::permission::external_boundaries_for_call(
          "shell",
          "shell",
          {
            {"command", "cat /etc/passwd"},
        },
          root,
          root);
        check(shell.size() == 1 && shell.front() == "/etc/*", "external: shell scan");

        auto const inside = dana::permission::external_boundaries_for_call(
          "shell",
          "shell",
          {
            {"command", "cargo build --release"},
        },
          root,
          root);
        check(inside.empty(), "external: shell inside");

        auto const edit = dana::permission::external_boundaries_for_call(
          "edit",
          "edit",
          {
            {"path", "/home/user/other/a.cpp"},
        },
          root,
          root);
        check(edit.size() == 1 && edit.front() == "/home/user/other/*", "external: edit path");
    }

} // namespace

int main() {
    test_wildcards();
    test_last_match_wins();
    test_default_asks();
    test_deny_wins_across_resources();
    test_ask_beats_allow_across_resources();
    test_override();
    test_fallback_only_settles_ask();
    test_assert_request();
    test_resources_for();
    test_action_for();
    test_universal_patterns();
    test_empty_resources_allow();
    test_resources_for_tools();
    test_save_for();
    test_site();
    test_capability_rules();
    test_default_policy();
    test_load_rules();
    test_external_boundary();
    test_external_boundaries_for_call();

    if (failures != 0) {
        std::cerr << failures << " permission test(s) failed\n";
        return 1;
    }
    std::cout << "permission tests passed\n";
    return 0;
}
