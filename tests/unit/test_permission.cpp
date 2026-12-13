// The semantic permission policy: wildcard matching, last-match-wins,
// deny > ask > allow across resources, and the override/fallback algebra.

#include "../../runtime/permission.hpp"

#include <iostream>
#include <string>
#include <string_view>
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
    using dana::permission::rule;

    void test_wildcards() {
        check(dana::permission::wildcard_match("*", "anything"), "wildcard: star matches a run");
        check(dana::permission::wildcard_match("git *", "git status"), "wildcard: prefix");
        check(!dana::permission::wildcard_match("git *", "npm install"), "wildcard: prefix rejects");
        check(dana::permission::wildcard_match("**/*.cpp", "src/a/b.cpp", true), "wildcard: ** crosses /");
        check(!dana::permission::wildcard_match("*.cpp", "src/a.cpp", true), "wildcard: * stops at /");
        check(dana::permission::wildcard_match("?.txt", "a.txt"), "wildcard: ? one char");
    }

    void test_last_match_wins() {
        auto subject = policy::from_rules({
          {"read",        "*", effect::allow},
          {"read", "secret/*",  effect::deny},
        });
        check(subject.evaluate("read", "src/a.cpp").verdict == effect::allow, "rules: earlier allow");
        check(subject.evaluate("read", "secret/key").verdict == effect::deny, "rules: later deny wins");
        check(subject.evaluate("read", "secret/key").matched, "rules: matched flag");
    }

    void test_default_asks() {
        auto       subject  = policy::from_rules({
          {"read", "*", effect::allow}
        });
        auto const decision = subject.evaluate("write", "a.cpp");
        check(decision.verdict == effect::ask, "rules: unmatched asks");
        check(!decision.matched, "rules: unmatched is not matched");
    }

    void test_deny_wins_across_resources() {
        auto                     subject = policy::from_rules({
          {"read",      "src/*", effect::allow},
          {"read", "src/secret",  effect::deny},
        });
        std::vector<std::string> resources{"src/a.cpp", "src/secret"};
        auto const               decision = subject.evaluate_all("read", resources);
        check(decision.verdict == effect::deny, "resources: deny beats allow");
    }

    void test_ask_beats_allow_across_resources() {
        auto                     subject = policy::from_rules({
          {"read", "src/*", effect::allow},
          {"read", "ask/*",   effect::ask},
        });
        std::vector<std::string> resources{"src/a.cpp", "ask/b.cpp"};
        auto const               decision = subject.evaluate_all("read", resources);
        check(decision.verdict == effect::ask, "resources: ask beats allow");
    }

    void test_override() {
        auto base    = policy::from_rules({
          {"read", "*", effect::allow}
        });
        auto next    = policy::from_rules({
          {"read", "secret/*", effect::deny}
        });
        auto subject = policy::override_with(base, next);
        check(subject.evaluate("read", "src/a.cpp").verdict == effect::allow, "override: base when next misses");
        check(subject.evaluate("read", "secret/key").verdict == effect::deny, "override: next wins");
    }

    void test_fallback_only_settles_ask() {
        auto base    = policy::from_rules({
          { "read", "*", effect::allow},
          {"write", "*",   effect::ask},
          {"shell", "*",  effect::deny},
        });
        auto grants  = policy::from_rules({
          {"write", "*", effect::allow},
          {"shell", "*", effect::allow},
        });
        auto subject = policy::fallback(base, grants);
        check(subject.evaluate("read", "a").verdict == effect::allow, "fallback: allow untouched");
        check(subject.evaluate("write", "a").verdict == effect::allow, "fallback: settles ask");
        check(subject.evaluate("shell", "ls").verdict == effect::deny, "fallback: cannot widen deny");
    }

    void test_assert_request() {
        auto subject = policy::from_rules({
          { "read", "*", effect::allow},
          {"write", "*",   effect::ask}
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
            {"command", "git status"}
        });
        check(shell.size() == 1 && shell.front() == "git status", "resources: shell command");

        auto const read = dana::permission::resources_for(
          "read",
          {
            {"path", "src/a.cpp"}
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
        check(!dana::permission::wildcard_match("*.cpp", "src/a.cpp", true), "universal: mixed stays path-aware");
    }

    void test_empty_resources_allow() {
        auto       subject  = policy::from_rules({
          {"read", "*", effect::deny}
        });
        auto const decision = subject.evaluate_all("read", {});
        check(decision.verdict == effect::allow, "empty resources: allow");
    }

    void test_resources_for_tools() {
        auto const grep = dana::permission::resources_for(
          "grep",
          {
            {"pattern", "TODO"},
            {   "path",  "src"}
        });
        check(grep.size() == 1 && grep.front() == "TODO", "resources: grep pattern wins over path");

        auto const glob = dana::permission::resources_for(
          "glob",
          {
            {"pattern", "**/*.cpp"}
        });
        check(glob.size() == 1 && glob.front() == "**/*.cpp", "resources: glob pattern");

        auto const subagent = dana::permission::resources_for(
          "subagent",
          {
            {"agent",     "explore"},
            { "task", "look around"}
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
            {"path", "src/a.cpp"}
        });
        check(read.size() == 1 && read.front() == "*", "save: read is universal");

        auto const grep = dana::permission::save_for(
          "grep",
          {
            {"pattern", "TODO"}
        });
        check(grep.size() == 1 && grep.front() == "*", "save: grep is universal");

        auto const subagent = dana::permission::save_for(
          "subagent",
          {
            {"agent", "explore"}
        });
        check(subagent.size() == 1 && subagent.front() == "explore", "save: subagent agent");

        auto const fetch = dana::permission::save_for(
          "webfetch",
          {
            {"url", "https://example.com/docs/page?q=1"}
        });
        check(fetch.size() == 2 && fetch.front() == "https://example.com" && fetch.back() == "https://example.com/*",
              "save: webfetch site origin");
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

    if (failures != 0) {
        std::cerr << failures << " permission test(s) failed\n";
        return 1;
    }
    std::cout << "permission tests passed\n";
    return 0;
}
