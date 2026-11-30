// tool_exec's per-turn call cap: the calls that did not run are named in the
// feedback blocks, so the model resends only those instead of re-deriving the
// whole batch.
#include "../../runtime/facts.hpp"
#include "../../runtime/stage.hpp"
#include "../../runtime/tool_exec.hpp"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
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

    std::optional<std::filesystem::path> resolve_existing(std::string_view wanted) {
        std::filesystem::path const path{std::string(wanted)};
        std::error_code             ec;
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

        [[nodiscard]] view make() {
            return view{.name = "test", .args = {}, .text = {}, .prior = prior, .env = env, .in = in};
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

        tool_exec::options opts;
        opts.max_calls     = 1;
        auto const outcome = tool_exec::run(ctx.make(), answer, opts);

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

        tool_exec::options opts;
        auto const         outcome = tool_exec::run(ctx.make(), answer, opts);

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

        tool_exec::options opts;
        opts.guard = [](tool_call::call const& call, std::string& reason) {
            if (call.name == "write") {
                reason = "write: blocked by the test guard\n";
                return false;
            }
            return true;
        };
        auto const outcome = tool_exec::run(ctx.make(), answer, opts);

        check(outcome.calls.size() == 1, "guard: the call was seen");
        check(outcome.failed_calls.size() == 1, "guard: the call failed");
        check_contains(outcome.blocks, "blocked by the test guard", "guard: the reason is fed back");
        check(!std::filesystem::exists(path), "guard: the rejected call did not run");
    }

} // namespace

int main() {
    test_dropped_calls_are_named();
    test_no_cap_has_no_drop_note();
    test_guard_rejects_before_running();

    if (failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("test_tool_exec: all checks passed\n");
    return 0;
}
