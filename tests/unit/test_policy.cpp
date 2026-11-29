// The command policy: the built-in read-only allowlist, its flag guards, the
// path-scoped edit/write defaults, the tool-call wrapper (`require_tool`) and
// the user/env overrides. Everything runs against a scratch XDG config and git
// root so the real user policy is never read.
#include "../../runtime/policy.hpp"
#include "../../runtime/stage.hpp"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <unistd.h>
#include <utility>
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

    struct scratch {
        std::filesystem::path root;

        scratch() {
            root = std::filesystem::temp_directory_path() /
                   ("prompt-policy-test-" + std::to_string(static_cast<long>(::getpid())));
            std::error_code ec;
            std::filesystem::remove_all(root, ec);
            std::filesystem::create_directories(root / "repo" / "src");
            std::filesystem::create_directories(root / "config");
            std::filesystem::create_directories(root / "outside");
        }

        scratch(scratch const&)            = delete;
        scratch& operator=(scratch const&) = delete;

        ~scratch() {
            std::error_code ec;
            std::filesystem::remove_all(root, ec);
        }
    };

    // Point the policy at a scratch config and clear every policy env var for the
    // lifetime of the scope.
    struct env_scope {
        std::vector<std::pair<std::string, std::optional<std::string>>> saved;

        explicit env_scope(std::filesystem::path const& config) {
            for (auto const* name :
                 {"PROMPT_POLICY_ALLOW",
                  "PROMPT_POLICY_DENY",
                  "PROMPT_INNER_ALLOW",
                  "PROMPT_INNER_YES",
                  "XDG_CONFIG_HOME"})
            {
                char const* value = std::getenv(name);
                saved.emplace_back(name, value == nullptr ? std::nullopt : std::optional<std::string>(value));
                ::unsetenv(name);
            }
            ::setenv("XDG_CONFIG_HOME", config.c_str(), 1);
        }

        env_scope(env_scope const&)            = delete;
        env_scope& operator=(env_scope const&) = delete;

        ~env_scope() {
            for (auto const& [name, value] : saved) {
                if (value) {
                    ::setenv(name.c_str(), value->c_str(), 1);
                } else {
                    ::unsetenv(name.c_str());
                }
            }
        }
    };

    environment make_env(scratch const& s) {
        environment env;
        env.git_root    = s.root / "repo";
        env.working_dir = s.root / "repo";
        return env;
    }

    policy::engine::action verdict(policy::engine const& engine, std::initializer_list<std::string_view> words) {
        std::vector<std::string_view> argv(words);
        return engine.decide(argv);
    }

    policy::engine::action
    tool_verdict(policy::engine const& engine, std::string_view name, std::initializer_list<std::string_view> words) {
        std::vector<std::string_view> argv(words);
        return engine.decide_tool(name, argv);
    }

    using action = policy::engine::action;

    void test_git(scratch const& s) {
        env_scope const      scope(s.root / "config");
        policy::engine const engine(make_env(s));

        check(verdict(engine, {"git", "status"}) == action::allow, "git status is allowed");
        check(verdict(engine, {"git", "status", "--short"}) == action::allow, "git status flags are allowed");
        check(verdict(engine, {"git", "status", "--porcelain=v2", "--branch"}) == action::allow,
              "git status porcelain is allowed");
        check(verdict(engine, {"git", "--no-pager", "status"}) == action::allow, "git --no-pager status is allowed");
        check(verdict(engine, {"git", "-P", "status"}) == action::allow, "git -P status is allowed");
        check(verdict(engine, {"git", "-c", "core.pager=cat", "status"}) == action::ask,
              "git -c asks (it can run a pager)");
        check(verdict(engine, {"git", "-C", "..", "status"}) == action::ask, "git -C asks");

        check(verdict(engine, {"git", "diff"}) == action::allow, "git diff is allowed");
        check(verdict(engine, {"git", "diff", "--stat"}) == action::allow, "git diff --stat is allowed");
        check(verdict(engine, {"git", "diff", "--output=out.patch"}) == action::ask,
              "git diff --output asks (it writes)");
        check(verdict(engine, {"git", "diff", "--ext-diff"}) == action::ask, "git diff --ext-diff asks (it executes)");
        check(verdict(engine, {"git", "log", "--oneline", "-5"}) == action::allow, "git log is allowed");
        check(verdict(engine, {"git", "log", "--show-signature"}) == action::ask, "git log --show-signature asks");
        check(verdict(engine, {"git", "show", "HEAD"}) == action::allow, "git show is allowed");
        check(verdict(engine, {"git", "grep", "TODO"}) == action::allow, "git grep is allowed");
        check(verdict(engine, {"git", "grep", "-O", "TODO"}) == action::ask, "git grep -O asks (it opens a pager)");
        check(verdict(engine, {"git", "blame", "src/a.cpp"}) == action::allow, "git blame is allowed");

        check(verdict(engine, {"git", "branch"}) == action::allow, "git branch lists");
        check(verdict(engine, {"git", "branch", "-a"}) == action::allow, "git branch -a lists");
        check(verdict(engine, {"git", "branch", "-v"}) == action::allow, "git branch -v lists");
        check(verdict(engine, {"git", "branch", "--contains", "main"}) == action::allow, "git branch --contains lists");
        check(verdict(engine, {"git", "branch", "feature"}) == action::ask, "git branch NAME creates a branch");
        check(verdict(engine, {"git", "branch", "-D", "feature"}) == action::ask, "git branch -D asks");
        check(verdict(engine, {"git", "tag"}) == action::allow, "git tag lists");
        check(verdict(engine, {"git", "tag", "-l", "v*"}) == action::allow, "git tag -l lists");
        check(verdict(engine, {"git", "tag", "v1"}) == action::ask, "git tag NAME creates a tag");
        check(verdict(engine, {"git", "tag", "-d", "v1"}) == action::ask, "git tag -d asks");

        check(verdict(engine, {"git", "stash", "list"}) == action::allow, "git stash list is allowed");
        check(verdict(engine, {"git", "stash", "show"}) == action::allow, "git stash show is allowed");
        check(verdict(engine, {"git", "stash"}) == action::ask, "git stash asks");
        check(verdict(engine, {"git", "worktree", "list"}) == action::allow, "git worktree list is allowed");
        check(verdict(engine, {"git", "worktree", "add", "x"}) == action::ask, "git worktree add asks");
        check(verdict(engine, {"git", "remote", "-v"}) == action::allow, "git remote -v is allowed");
        check(verdict(engine, {"git", "remote", "add", "origin", "x"}) == action::ask, "git remote add asks");
        check(verdict(engine, {"git", "config", "--get", "user.name"}) == action::allow, "git config --get is allowed");
        check(verdict(engine, {"git", "config", "user.name"}) == action::allow, "git config KEY reads");
        check(verdict(engine, {"git", "config", "user.name", "x"}) == action::ask, "git config KEY VALUE writes");
        check(verdict(engine, {"git", "config", "--unset", "user.name"}) == action::ask, "git config --unset asks");
        check(verdict(engine, {"git", "reflog"}) == action::allow, "git reflog is allowed");
        check(verdict(engine, {"git", "reflog", "expire"}) == action::ask, "git reflog expire asks");
        check(verdict(engine, {"git", "rev-parse", "HEAD"}) == action::allow, "git rev-parse is allowed");
        check(verdict(engine, {"git", "ls-files"}) == action::allow, "git ls-files is allowed");
        check(verdict(engine, {"git", "cat-file", "-p", "HEAD"}) == action::allow, "git cat-file is allowed");

        check(verdict(engine, {"git", "commit", "-m", "x"}) == action::ask, "git commit asks");
        check(verdict(engine, {"git", "push"}) == action::ask, "git push asks");
        check(verdict(engine, {"git", "reset", "--hard"}) == action::ask, "git reset asks");
        check(verdict(engine, {"git", "clean", "-fd"}) == action::ask, "git clean asks");
        check(verdict(engine, {"git", "fetch"}) == action::ask, "git fetch asks");
    }

    void test_read_only(scratch const& s) {
        env_scope const      scope(s.root / "config");
        policy::engine const engine(make_env(s));

        check(verdict(engine, {"ls", "-la"}) == action::allow, "ls is allowed");
        check(verdict(engine, {"cat", "src/a.cpp"}) == action::allow, "cat is allowed");
        check(verdict(engine, {"head", "-n", "5", "src/a.cpp"}) == action::allow, "head is allowed");
        check(verdict(engine, {"grep", "-n", "TODO", "src"}) == action::allow, "grep is allowed");
        check(verdict(engine, {"find", ".", "-name", "*.cpp"}) == action::allow, "find is allowed");
        check(verdict(engine, {"find", ".", "-delete"}) == action::ask, "find -delete asks");
        check(verdict(engine, {"find", ".", "-exec", "rm", "{}", "+"}) == action::ask, "find -exec asks");
        check(verdict(engine, {"find", ".", "-fprint", "out"}) == action::ask, "find -fprint asks");
        check(verdict(engine, {"sort", "src/a.cpp"}) == action::allow, "sort is allowed");
        check(verdict(engine, {"sort", "-o", "out", "src/a.cpp"}) == action::ask, "sort -o asks");
        check(verdict(engine, {"sort", "--compress-program=rm", "src/a.cpp"}) == action::ask,
              "sort --compress-program asks");
        check(verdict(engine, {"tree", "-L", "2"}) == action::allow, "tree is allowed");
        check(verdict(engine, {"tree", "-o", "out"}) == action::ask, "tree -o asks");
        check(verdict(engine, {"date"}) == action::allow, "date is allowed");
        check(verdict(engine, {"date", "-s", "now"}) == action::ask, "date -s asks");
        check(verdict(engine, {"rg", "TODO"}) == action::allow, "rg is allowed");
        check(verdict(engine, {"rg", "--pre", "cat", "TODO"}) == action::ask, "rg --pre asks");
        check(verdict(engine, {"rg", "-z", "TODO"}) == action::ask, "rg -z asks");
        check(verdict(engine, {"rg", "-nz", "TODO"}) == action::ask, "rg -nz asks");

        check(verdict(engine, {"sudo", "rm", "-rf", "/"}) == action::deny, "sudo is denied");
        check(verdict(engine, {"rm", "-rf", "/"}) == action::ask, "rm asks");
        check(verdict(engine, {"bash", "-c", "git status"}) == action::ask, "a shell asks");
        check(verdict(engine, {"./git", "status"}) == action::ask, "a relative ./git asks");
        check(verdict(engine, {"./ls"}) == action::ask, "a relative ./ls asks");
        check(verdict(engine, {"/usr/bin/git", "status"}) == action::allow, "an absolute git is allowed");
    }

    void test_edit_write(scratch const& s) {
        env_scope const      scope(s.root / "config");
        policy::engine const engine(make_env(s));

        check(verdict(engine, {"edit", "--line", "1", "--new", "x", "src/a.cpp"}) == action::allow,
              "editing inside the repo is allowed");
        check(verdict(engine, {"edit", "--old", "a", "--new", "b", "src/a.cpp"}) == action::allow,
              "editing a repo file with --old is allowed");
        check(verdict(engine, {"edit", "--line", "1", "--new", "x", "../outside/a.cpp"}) == action::ask,
              "editing outside the repo asks");
        check(verdict(engine, {"edit", "--line", "1", "--new", "x", "/etc/passwd"}) == action::ask,
              "editing an absolute outside path asks");
        check(verdict(engine, {"write", "--content", "x", "src/new.cpp"}) == action::allow,
              "writing inside the repo is allowed");
        check(verdict(engine, {"write", "--content", "x", "/tmp/x"}) == action::ask, "writing outside the repo asks");
        check(verdict(engine, {"write", "--content", "x", ".git/hooks/pre-commit"}) == action::ask,
              "writing a git hook asks");
        check(verdict(engine, {"write", "--content", "x", ".prompt/policy"}) == action::ask, "writing the policy asks");
        check(verdict(engine, {"edit", "--line", "1", "--new", "x", ".git/config"}) == action::ask,
              "editing the git config asks");

        std::error_code ec;
        std::filesystem::create_directory_symlink(s.root / "outside", s.root / "repo" / "link", ec);
        if (!ec) {
            check(verdict(engine, {"write", "--content", "x", "link/x"}) == action::ask,
                  "a symlink that escapes the repo asks");
        }
    }

    void test_tools(scratch const& s) {
        env_scope const      scope(s.root / "config");
        policy::engine const engine(make_env(s));

        check(tool_verdict(engine, "edit", {"--line", "1", "--new", "x", "src/a.cpp"}) == action::allow,
              "the edit tool is allowed inside the repo");
        check(tool_verdict(engine, "edit", {"--line", "1", "--new", "x", "/etc/passwd"}) == action::ask,
              "the edit tool asks outside the repo");
        check(tool_verdict(engine, "write", {"--content", "x", "src/new.cpp"}) == action::allow,
              "the write tool is allowed inside the repo");
        check(tool_verdict(engine, "cli", {"git", "status"}) == action::allow, "the cli tool is checked as git status");
        check(tool_verdict(engine, "cli", {"--head", "10", "git", "status"}) == action::allow,
              "cli --head is skipped when checking the command");
        check(tool_verdict(engine, "cli", {"git", "status; rm -rf /"}) == action::ask, "a compound cli command asks");
        check(tool_verdict(engine, "cli", {"rm", "-rf", "/"}) == action::ask, "a cli rm asks");
        check(tool_verdict(engine, "cli", {"sudo", "rm", "-rf", "/"}) == action::deny, "a cli sudo is denied");
        check(tool_verdict(engine, "run", {"test"}) == action::ask, "the run tool asks");
    }

    void test_overrides(scratch const& s) {
        env_scope const scope(s.root / "config");
        auto const      policy_dir = s.root / "config" / "prompt";
        std::filesystem::create_directories(policy_dir);
        {
            std::ofstream file(policy_dir / "policy");
            file << "ask git status\n";
        }

        policy::engine const engine(make_env(s));
        check(verdict(engine, {"git", "status"}) == action::ask, "a user ask overrides the built-in allow");
        check(verdict(engine, {"git", "status", "--short"}) == action::ask, "the user ask covers the argument prefix");
        check(verdict(engine, {"git", "diff"}) == action::allow, "an unrelated built-in allow survives");

        // A user deny for the whole program overrides the built-in guard.
        {
            std::ofstream file(policy_dir / "policy");
            file << "deny git\n";
        }
        policy::engine const denied(make_env(s));
        check(verdict(denied, {"git", "status"}) == action::deny, "a user deny overrides the built-in allow");
    }

    void test_env_deny(scratch const& s) {
        env_scope const scope(s.root / "config");
        ::setenv("PROMPT_POLICY_DENY", "git", 1);
        policy::engine const engine(make_env(s));
        check(verdict(engine, {"git", "status"}) == action::deny, "PROMPT_POLICY_DENY overrides the built-in allow");
    }

} // namespace

int main() {
    scratch const s;

    test_git(s);
    test_read_only(s);
    test_edit_write(s);
    test_tools(s);
    test_overrides(s);
    test_env_deny(s);

    if (failures != 0) {
        std::fprintf(stderr, "%d policy check(s) failed\n", failures);
        return 1;
    }
    std::printf("all policy tests passed\n");
    return 0;
}
