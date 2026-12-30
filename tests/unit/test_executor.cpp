// The single per-call executor: typed errors for an unknown tool, bad arguments
// and a deferred background request, plus the happy path and content bounding.
#include "../../runtime/basic_context.hpp"
#include "../../runtime/catalog_context.hpp"
#include "../../runtime/facts.hpp"
#include "../../runtime/stage.hpp"
#include "../../runtime/tool_call.hpp"
#include "../../runtime/tool_exec.hpp"
#include "../../runtime/tool_registry.hpp"
#include "../../runtime/tool_result.hpp"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <nlohmann/json.hpp>
#include <optional>
#include <print>
#include <string>
#include <string_view>
#include <system_error>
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

    void check_contains(std::string const& haystack, std::string_view needle, char const* what) {
        if (haystack.find(needle) == std::string::npos) {
            std::println(stderr, "FAIL: {} (missing '{}' in:\n{})", what, std::string(needle), haystack);
            ++failures;
        }
    }

    std::optional<std::filesystem::path> resolve_existing(std::string_view wanted) {
        std::filesystem::path path{std::string(wanted)};
        std::error_code       ec;
        if (std::filesystem::is_regular_file(path, ec) || std::filesystem::is_directory(path, ec)) {
            return path;
        }
        return std::nullopt;
    }

    struct fixture {
        facts        prior;
        environment  env;
        stdin_source in;

        fixture() {
            env.resolve_input_file = &resolve_existing;
        }

        [[nodiscard]] basic_context make(dana::access granted = dana::access::all) {
            return {"test", {}, prior, env, in, {}, 0, {}, nullptr, std::nullopt, granted};
        }

        [[nodiscard]] catalog_context context(dana::access granted = dana::access::all) {
            return catalog_context{
              .session_id = {},
              .workspace  = env.working_dir.string(),
              .prior      = &prior,
              .granted    = granted,
            };
        }

        template <typename Fn>
        decltype(auto) with_context(dana::access granted, Fn&& fn) {
            auto                      c = make(granted);
            dana::dynamic_scope const scope{c};
            return fn();
        }

        template <typename Fn>
        decltype(auto) with_context(Fn&& fn) {
            return with_context(dana::access::all, fn);
        }
    };

    tool_call::call read_call(std::filesystem::path const& path, nlohmann::json input = {}) {
        if (input.is_null()) {
            input = {
              {"file", path.string()},
            };
        }
        return tool_call::call{.name = "read", .input = std::move(input), .block = {}};
    }

    void test_happy_path() {
        auto const path = std::filesystem::temp_directory_path() / "dana_executor_ok.txt";
        std::ofstream(path) << "alpha\nbeta\n";

        fixture ctx;
        auto    call   = read_call(path);
        call.id        = "call_0_0";
        auto const res = ctx.with_context([&] {
            return execute_tool(call, ctx.context());
        });

        check(ok(res), "happy: result is ok");
        check(res.status == tool_status::ok, "happy: no typed error");
        check(res.call_id == "call_0_0", "happy: call id is propagated");
        check(res.name == "read", "happy: name is propagated");
        check_contains(res.content, "alpha", "happy: content carries the file");

        std::error_code ec;
        std::filesystem::remove(path, ec);
    }

    void test_unknown_tool() {
        fixture    ctx;
        auto const res = ctx.with_context([&] {
            return execute_tool(
              tool_call::call{.name = "definitely_not_a_tool", .input = nlohmann::json::object(), .block = {}},
              ctx.context());
        });
        check(!ok(res), "unknown: not ok");
        check(res.status == tool_status::unknown_tool, "unknown: typed error");
        check(to_exit_code(res.status) == 2, "unknown: usage exit code");
    }

    void test_invalid_arguments() {
        fixture    ctx;
        auto const res = ctx.with_context([&] {
            return execute_tool(tool_call::call{.name = "read", .input = {{"not_a_parameter", 1}}, .block = {}},
                                ctx.context());
        });
        check(!ok(res), "invalid: not ok");
        check(res.status == tool_status::invalid_arguments, "invalid: typed error");
    }

    void test_missing_required_operand() {
        fixture    ctx;
        auto const res = ctx.with_context([&] {
            return execute_tool(tool_call::call{.name = "read", .input = nlohmann::json::object(), .block = {}},
                                ctx.context());
        });
        check(!ok(res), "missing: not ok");
        check(res.status == tool_status::invalid_arguments, "missing: typed error");
    }

    void test_background_is_unavailable() {
        auto const path = std::filesystem::temp_directory_path() / "dana_executor_bg.txt";
        std::ofstream(path) << "alpha\n";

        fixture              ctx;
        tool_execute_options opts;
        opts.background = true;
        auto const res  = ctx.with_context([&] {
            return execute_tool(read_call(path), ctx.context(), opts);
        });

        check(!ok(res), "background: not ok");
        check(res.status == tool_status::unavailable, "background: typed error");

        std::error_code ec;
        std::filesystem::remove(path, ec);
    }

    void test_todowrite() {
        auto const      dir = std::filesystem::temp_directory_path() / "dana_executor_todos";
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
        ::setenv("PROMPT_STATE_DIR", dir.c_str(), 1);

        fixture ctx;
        auto    call = tool_call::call{
          .name = "todowrite",
          .input =
            {
                    {
                "todos",
                nlohmann::json::array({
                  {{"content", "inspect the repo"}, {"status", "in_progress"}},
                  {{"content", "write the fix"}, {"status", "pending"}},
                }),
              }, },
          .block = {},
        };
        tool_execute_options opts;
        opts.yes       = true;
        auto const res = ctx.with_context([&] {
            return execute_tool(call, ctx.context(), opts);
        });
        check(ok(res), "todowrite: ok");
        check_contains(res.content, "2 item(s)", "todowrite: count");
        check_contains(res.content, "1 in progress", "todowrite: in-progress count");

        auto bad  = call;
        bad.input = {
          {"todos", nlohmann::json::array({{{"content", "x"}, {"status", "bogus"}}})},
        };
        auto const rejected = ctx.with_context([&] {
            return execute_tool(bad, ctx.context(), opts);
        });
        check(!ok(rejected), "todowrite: invalid status rejected");
        check(rejected.status == tool_status::invalid_arguments, "todowrite: typed argument error");
    }

    void test_question() {
        fixture                ctx;
        question::ask_fn const ask = [](std::vector<question::item> const& items) -> std::optional<question::answer> {
            question::answer answer;
            answer.selected.resize(items.size());
            answer.custom.resize(items.size());
            if (!items.empty() && !items.front().options.empty()) {
                answer.selected.front().push_back(items.front().options.front().label);
            }
            return answer;
        };
        auto context         = ctx.context();
        context.ask_question = &ask;

        auto const call = tool_call::call{
          .name = "question",
          .input =
            {
                    {
                "questions",
                nlohmann::json::array({
                  {
                    {"question", "Which database?"},
                    {"header", "Database"},
                    {
                      "options",
                      nlohmann::json::array({
                        {{"label", "sqlite"}, {"description", "embedded"}},
                        {{"label", "postgres"}, {"description", "server"}},
                      }),
                    },
                  },
                }),
              }, },
          .block = {},
        };
        tool_execute_options opts;
        opts.yes       = true;
        auto const res = ctx.with_context([&] {
            return execute_tool(call, context, opts);
        });
        check(ok(res), "question: ok");
        check_contains(res.content, "sqlite", "question: selected label");
        check(res.value.has_value(), "question: structured value");

        auto dismissed = ctx.context();
        check(dismissed.ask_question == nullptr, "question: no channel by default");
        auto const cancelled = ctx.with_context([&] {
            return execute_tool(call, dismissed, opts);
        });
        check(!ok(cancelled), "question: no channel is not ok");
        check(cancelled.status == tool_status::unavailable, "question: no channel is unavailable");
    }

    void test_patch() {
        auto const      dir = std::filesystem::temp_directory_path() / "dana_executor_patch";
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
        std::filesystem::create_directories(dir, ec);
        auto const existing = dir / "existing.txt";
        std::ofstream(existing) << "alpha\nbeta\ngamma\n";

        std::string const diff =
          "--- a/" + existing.string() + "\n+++ b/" + existing.string() +
          "\n@@ -1,3 +1,3 @@\n alpha\n-beta\n+BETA\n gamma\n"
          "--- /dev/null\n+++ b/" +
          (dir / "new.txt").string() + "\n@@ -0,0 +1,2 @@\n+one\n+two\n";

        fixture              ctx;
        tool_execute_options opts;
        opts.yes        = true;
        auto const call = tool_call::call{
          .name  = "patch",
          .input = {{"patchText", diff}},
          .block = {},
        };
        auto const res = ctx.with_context([&] {
            return execute_tool(call, ctx.context(), opts);
        });
        check(ok(res), "patch: ok");

        std::ifstream     modified(existing);
        std::string const body((std::istreambuf_iterator<char>(modified)), std::istreambuf_iterator<char>());
        check(body == "alpha\nBETA\ngamma\n", "patch: hunk applied");

        std::ifstream     created(dir / "new.txt");
        std::string const fresh((std::istreambuf_iterator<char>(created)), std::istreambuf_iterator<char>());
        check(fresh == "one\ntwo\n", "patch: new file created");

        auto const bad = tool_call::call{
          .name = "patch",
          .input =
            {
                    {
                "patchText",
                "--- a/" + existing.string() + "\n+++ b/" + existing.string() + "\n@@ -1,1 +1,1 @@\n-not present\n+x\n",
              }, },
          .block = {},
        };
        auto const rejected = ctx.with_context([&] {
            return execute_tool(bad, ctx.context(), opts);
        });
        check(!ok(rejected), "patch: missing context is rejected");
        check(rejected.status == tool_status::invalid_arguments, "patch: typed argument error");

        auto const cpp = dir / "broken.cpp";
        std::ofstream(cpp) << "int helper() {\n    return 1;\n}\n";
        std::string const invalid_diff = "--- a/" + cpp.string() + "\n+++ b/" + cpp.string() +
                                         "\n@@ -1,3 +1,3 @@\n int helper() {\n-    return 1;\n+    return 1\n }\n";
        auto const        invalid_call = tool_call::call{
          .name  = "patch",
          .input = {{"patchText", invalid_diff}},
          .block = {},
        };
        auto const syntax_rejected = ctx.with_context([&] {
            return execute_tool(invalid_call, ctx.context(), opts);
        });
        check(!ok(syntax_rejected), "patch: syntax-breaking patch is rejected");
        check(syntax_rejected.status == tool_status::invalid_arguments, "patch: syntax error is a typed error");
        {
            std::ifstream     input(cpp);
            std::string const content((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
            check(content == "int helper() {\n    return 1;\n}\n",
                  "patch: rejected syntax edit leaves the file unchanged");
        }

        auto const allowed_call = tool_call::call{
          .name  = "patch",
          .input = {{"patchText", invalid_diff}, {"allowSyntaxErrors", true}},
          .block = {},
        };
        auto const syntax_allowed = ctx.with_context([&] {
            return execute_tool(allowed_call, ctx.context(), opts);
        });
        check(ok(syntax_allowed), "patch: allowSyntaxErrors permits the patch");
        {
            std::ifstream     input(cpp);
            std::string const content((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
            check(content == "int helper() {\n    return 1\n}\n", "patch: opt-out writes the change");
        }

        std::filesystem::remove_all(dir, ec);
    }

    void test_subagent_validation() {
        fixture              ctx;
        tool_execute_options opts;
        opts.yes = true;

        auto const missing_chain = tool_call::call{
          .name  = "subagent",
          .input = {{"agent", "build"}, {"description", "x"}, {"prompt", "do it"}},
          .block = {},
        };
        auto const unavailable = ctx.with_context([&] {
            return execute_tool(missing_chain, ctx.context(), opts);
        });
        check(!ok(unavailable), "subagent: no chain is not ok");
        check(unavailable.status == tool_status::unavailable, "subagent: no chain is unavailable");
    }

    void test_capability_enforcement() {
        auto const      path = std::filesystem::temp_directory_path() / "dana_executor_capability.txt";
        std::error_code ec;
        {
            std::ofstream out(path);
            out << "alpha\n";
        }

        fixture              ctx;
        tool_execute_options opts;
        opts.yes = true;

        auto const read    = read_call(path);
        auto const allowed = ctx.with_context(dana::access::read, [&] {
            return execute_tool(read, ctx.context(dana::access::read), opts);
        });
        check(ok(allowed), "capability: read is allowed with read access");
        check_contains(allowed.content, "alpha", "capability: allowed read returns content");

        auto const write = tool_call::call{
          .name  = "write",
          .input = {{"file", path.string()}, {"content", "beta\n"}},
          .block = {},
        };
        auto const denied = ctx.with_context(dana::access::read, [&] {
            return execute_tool(write, ctx.context(dana::access::read), opts);
        });
        check(!ok(denied), "capability: write is denied without write access");
        check(denied.status == tool_status::permission_denied, "capability: denial is permission_denied");
        check_contains(denied.error_message, "missing capability: write", "capability: denial names missing bits");
        {
            std::ifstream     in(path);
            std::string const body((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            check(body == "alpha\n", "capability: denied write did not touch the file");
        }

        // The catalog context grant is intersected with the invocation grant.
        auto const intersected = ctx.with_context(dana::access::all, [&] {
            return execute_tool(write, ctx.context(dana::access::read), opts);
        });
        check(intersected.status == tool_status::permission_denied,
              "capability: context grant narrows the invocation grant");

        // Network access is a separate atom: reading a URL still needs it.
        auto const url_call = read_call("https://example.invalid/never-fetched");
        auto const no_net   = ctx.with_context(dana::access::read, [&] {
            return execute_tool(url_call, ctx.context(dana::access::read), opts);
        });
        check(no_net.status == tool_status::permission_denied, "capability: URL read is denied without network");
        check_contains(no_net.error_message,
                       "missing capability: network_read",
                       "capability: URL read needs network_read");

        // `run` executes the project build script, so it needs write as well as
        // execution and is denied under a read-only grant.
        auto const run_call   = tool_call::call{.name = "run", .input = nlohmann::json::object(), .block = {}};
        auto const run_denied = ctx.with_context(dana::read_only_access(), [&] {
            return execute_tool(run_call, ctx.context(dana::read_only_access()), opts);
        });
        check(run_denied.status == tool_status::permission_denied, "capability: run denied without write");
        check_contains(run_denied.error_message, "missing capability: write", "capability: run needs write");

        // A mutating cli command needs write; a read-only command does not.
        auto const mutating_cli = tool_call::call{
          .name  = "cli",
          .input = {{"command", "rm -rf build"}},
          .block = {},
        };
        auto const cli_denied = ctx.with_context(dana::read_only_access(), [&] {
            return execute_tool(mutating_cli, ctx.context(dana::read_only_access()), opts);
        });
        check(cli_denied.status == tool_status::permission_denied, "capability: mutating cli denied");
        check_contains(cli_denied.error_message, "missing capability: write", "capability: mutating cli needs write");

        auto const read_cli = tool_call::call{
          .name  = "cli",
          .input = {{"command", "git status --short"}},
          .block = {},
        };
        auto const cli_allowed = ctx.with_context(dana::read_only_access(), [&] {
            return execute_tool(read_cli, ctx.context(dana::read_only_access()), opts);
        });
        check(ok(cli_allowed), "capability: read-only cli allowed");

        // Per-call capability refinement on clang-tidy: +fix needs write, while
        // +fix-dry only needs execution.
        auto const* tidy = find_tool("clang-tidy");
        check(tidy != nullptr, "capability: clang-tidy is registered");
        if (tidy != nullptr) {
            auto const fix_call = tool_call::call{
              .name  = "clang-tidy",
              .input = {{"fix", true}},
              .block = {},
            };
            auto const dry_call = tool_call::call{
              .name  = "clang-tidy",
              .input = {{"fix", true}, {"fix-dry", true}},
              .block = {},
            };
            check(required_for_call(*tidy, fix_call) == (dana::access::executable | dana::access::write),
                  "capability: clang-tidy fix needs write");
            check(required_for_call(*tidy, dry_call) == dana::access::executable,
                  "capability: clang-tidy fix-dry needs only execution");
        }

        std::filesystem::remove(path, ec);
    }

    void test_content_is_bounded() {
        auto const path = std::filesystem::temp_directory_path() / "dana_executor_long.txt";
        std::ofstream(path) << "0123456789abcdefghijklmnopqrstuvwxyz\n";

        fixture              ctx;
        tool_execute_options opts;
        opts.max_content_bytes = 8;
        auto const res         = ctx.with_context([&] {
            return execute_tool(read_call(path), ctx.context(), opts);
        });

        check(ok(res), "bounded: the call still succeeds");
        check_contains(res.content, "[truncated", "bounded: truncation is explicit");

        std::error_code ec;
        std::filesystem::remove(path, ec);
    }

} // namespace

int main() {
    test_happy_path();
    test_unknown_tool();
    test_invalid_arguments();
    test_missing_required_operand();
    test_background_is_unavailable();
    test_todowrite();
    test_question();
    test_patch();
    test_subagent_validation();
    test_capability_enforcement();
    test_content_is_bounded();

    if (failures != 0) {
        std::println(stderr, "{} check(s) failed", failures);
        return 1;
    }
    std::println("test_executor: all checks passed");
    return 0;
}
