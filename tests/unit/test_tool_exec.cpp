// tool_exec's per-turn call cap: the calls that did not run are named in the
// feedback blocks, so the model resends only those instead of re-deriving the
// whole batch.
#include "../../runtime/errors.hpp"
#include "../../runtime/facts.hpp"
#include "../../runtime/stage.hpp"
#include "../../runtime/tool_exec.hpp"

#include <cstdio>
#include <filesystem>
#include <fstream>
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

    void check_not_contains(std::string const& haystack, std::string_view needle, char const* what) {
        if (haystack.find(needle) != std::string::npos) {
            std::println(stderr, "FAIL: {} (unexpected '{}')", what, std::string(needle));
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

        [[nodiscard]] basic_context make() {
            return {"test", {}, prior, env, in};
        }

        template <typename Fn>
        decltype(auto) with_context(Fn&& fn) {
            auto                      c = make();
            dana::dynamic_scope const scope{c};
            return fn();
        }
    };

    std::string read_call(std::filesystem::path const& path, int offset) {
        return R"({"tool": "read", "input": {"file": ")" + path.string() + R"(", "offset": )" + std::to_string(offset) +
               "}}";
    }

    void test_dropped_calls_are_named() {
        auto const path = std::filesystem::temp_directory_path() / "dana_tool_exec_drop.txt";
        std::ofstream(path) << "alpha\nbeta\n";

        fixture ctx;
        // Distinct inputs: identical calls are deduplicated before the cap.
        std::string const answer = read_call(path, 1) + "\n" + read_call(path, 2) + "\n" + read_call(path, 3) + "\n";

        tool_batch_options opts;
        opts.max_calls     = 1;
        auto const outcome = ctx.with_context([&] {
            return run_tools_in_text(answer, opts);
        });

        check(outcome.calls.size() == 1, "cap: only max_calls ran");
        check_contains(outcome.blocks, "dropped 2 call(s)", "cap: drop count");
        check_contains(outcome.blocks, "per-turn limit is 1", "cap: names the limit");
        check_contains(outcome.blocks, path.string(), "cap: names each dropped call");

        std::error_code ec;
        std::filesystem::remove(path, ec);
    }

    void test_no_cap_has_no_drop_note() {
        auto const path = std::filesystem::temp_directory_path() / "dana_tool_exec_nocap.txt";
        std::ofstream(path) << "alpha\n";

        fixture           ctx;
        std::string const answer = read_call(path, 1) + "\n";

        tool_batch_options opts;
        auto const         outcome = ctx.with_context([&] {
            return run_tools_in_text(answer, opts);
        });

        check(outcome.calls.size() == 1, "no cap: the call ran");
        check_not_contains(outcome.blocks, "dropped", "no cap: no drop note");

        std::error_code ec;
        std::filesystem::remove(path, ec);
    }

    // The guard runs before the prompt: a rejected call is reported as a failed
    // block and its side effect never happens.
    void test_guard_rejects_before_running() {
        auto const      path = std::filesystem::temp_directory_path() / "dana_tool_exec_guard.txt";
        std::error_code ec;
        std::filesystem::remove(path, ec);

        fixture           ctx;
        std::string const answer = R"({"tool": "write", "input": {"file": ")" + path.string() + R"("}})";

        tool_batch_options opts;
        opts.guard = [](tool_call::call const& call, std::string& reason) {
            if (call.name == "write") {
                reason = "write: blocked by the test guard\n";
                return false;
            }
            return true;
        };
        auto const outcome = ctx.with_context([&] {
            return run_tools_in_text(answer, opts);
        });

        check(outcome.calls.size() == 1, "guard: the call was seen");
        check(outcome.failed_calls.size() == 1, "guard: the call failed");
        check_contains(outcome.blocks, "blocked by the test guard", "guard: the reason is fed back");
        check(!std::filesystem::exists(path), "guard: the rejected call did not run");
    }

    // Progress hooks fire once per call: `on_start` before execution and
    // `on_result` after, including when the guard rejects the call (so an
    // editor's "in progress" entry always closes).
    void test_progress_hooks() {
        auto const      path = std::filesystem::temp_directory_path() / "dana_tool_exec_progress.txt";
        std::error_code ec;
        std::filesystem::remove(path, ec);
        std::ofstream(path) << "alpha\n";

        fixture           ctx;
        std::string const answer = read_call(path, 1);

        std::vector<std::string> started;
        std::vector<std::string> finished;
        tool_batch_options       opts;
        opts.on_start = [&started](tool_call::call const& call) {
            started.push_back(call.name);
        };
        opts.on_result = [&finished](tool_call::call const& call, tool_result const& result) {
            finished.push_back(call.name + ":" + std::to_string(to_exit_code(result.status)));
        };
        auto const outcome = ctx.with_context([&] {
            return run_tools_in_text(answer, opts);
        });

        check(outcome.calls.size() == 1, "progress: the call ran");
        check(started == std::vector<std::string>{"read"}, "progress: start fired once");
        check(finished == std::vector<std::string>{"read:0"}, "progress: result fired once");

        std::filesystem::remove(path, ec);
    }

    // A path outside the workspace asks `external_directory` before the action's
    // own rule. The ask is rejected here so the write never happens.
    void test_external_directory_preflight() {
        auto const      root    = std::filesystem::temp_directory_path() / "dana_tool_exec_root";
        auto const      outside = std::filesystem::temp_directory_path() / "dana_tool_exec_outside";
        std::error_code ec;
        std::filesystem::create_directories(root, ec);
        std::filesystem::create_directories(outside, ec);

        fixture ctx;
        ctx.env.git_root    = root;
        ctx.env.working_dir = root;

        auto const               subject = permission::default_agent_policy();
        std::vector<std::string> asked;
        tool_batch_options       opts;
        opts.permission_policy = &subject;
        opts.ask               = [&asked](permission::request const& req) {
            asked.push_back(req.action);
            return permission::reply{.kind = permission::reply_kind::reject, .feedback = "no"};
        };

        std::string const answer = R"({"tool": "write", "input": {"file": ")" + (outside / "x.txt").string() + R"("}})";
        bool              aborted = false;
        try {
            (void) ctx.with_context([&] {
                return run_tools_in_text(answer, opts);
            });
        } catch (tool_error const& err) {
            aborted = std::string_view{err.what()} == "no";
        }

        check(aborted, "external: outside write aborts");
        check(!asked.empty() && asked.front() == "external_directory", "external: asks external_directory");
        check(!std::filesystem::exists(outside / "x.txt"), "external: rejected write did not run");

        std::filesystem::remove_all(root, ec);
        std::filesystem::remove_all(outside, ec);
    }

    void test_progress_hooks_on_guard_reject() {
        auto const      path = std::filesystem::temp_directory_path() / "dana_tool_exec_progress_guard.txt";
        std::error_code ec;
        std::filesystem::remove(path, ec);

        fixture           ctx;
        std::string const answer = R"({"tool": "write", "input": {"file": ")" + path.string() + R"("}})";

        std::vector<std::string> started;
        std::vector<std::string> finished;
        tool_batch_options       opts;
        opts.guard = [](tool_call::call const&, std::string& reason) {
            reason = "blocked\n";
            return false;
        };
        opts.on_start = [&started](tool_call::call const& call) {
            started.push_back(call.name);
        };
        opts.on_result = [&finished](tool_call::call const& call, tool_result const& result) {
            finished.push_back(call.name + ":" + std::to_string(to_exit_code(result.status)));
        };
        auto const outcome = ctx.with_context([&] {
            return run_tools_in_text(answer, opts);
        });

        check(outcome.failed_calls.size() == 1, "guard progress: the call failed");
        check(started == std::vector<std::string>{"write"}, "guard progress: start fired");
        check(finished == std::vector<std::string>{"write:1"}, "guard progress: result fired");
        check(!std::filesystem::exists(path), "guard progress: the call did not run");
    }

} // namespace

int main() {
    test_dropped_calls_are_named();
    test_no_cap_has_no_drop_note();
    test_guard_rejects_before_running();
    test_progress_hooks();
    test_external_directory_preflight();
    test_progress_hooks_on_guard_reject();

    if (failures != 0) {
        std::println(stderr, "{} check(s) failed", failures);
        return 1;
    }
    std::println("test_tool_exec: all checks passed");
    return 0;
}
