// The single per-call executor: typed errors for an unknown tool, bad arguments
// and a deferred background request, plus the happy path and content bounding.
#include "../../runtime/catalog_context.hpp"
#include "../../runtime/facts.hpp"
#include "../../runtime/stage.hpp"
#include "../../runtime/tool_call.hpp"
#include "../../runtime/tool_exec.hpp"
#include "../../runtime/tool_result.hpp"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>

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

        [[nodiscard]] catalog_context context() {
            return catalog_context{.session_id = {}, .workspace = env.working_dir.string(), .prior = prior};
        }
    };

    tool_call::call read_call(std::filesystem::path const& path, nlohmann::json input = {}) {
        if (input.is_null()) {
            input = {
              {"file", path.string()}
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
        auto const res = tool_exec::execute(ctx.make(), call, ctx.context());

        check(res.ok(), "happy: result is ok");
        check(res.error == error_kind::none, "happy: no typed error");
        check(res.call_id == "call_0_0", "happy: call id is propagated");
        check(res.name == "read", "happy: name is propagated");
        check_contains(res.content, "alpha", "happy: content carries the file");

        std::error_code ec;
        std::filesystem::remove(path, ec);
    }

    void test_unknown_tool() {
        fixture    ctx;
        auto const res = tool_exec::execute(
          ctx.make(),
          tool_call::call{.name = "definitely_not_a_tool", .input = nlohmann::json::object(), .block = {}},
          ctx.context());
        check(!res.ok(), "unknown: not ok");
        check(res.error == error_kind::unknown_tool, "unknown: typed error");
        check(res.exit_code == 2, "unknown: usage exit code");
    }

    void test_invalid_arguments() {
        fixture    ctx;
        auto const res = tool_exec::execute(
          ctx.make(),
          tool_call::call{.name = "read", .input = {{"not_a_parameter", 1}}, .block = {}},
          ctx.context());
        check(!res.ok(), "invalid: not ok");
        check(res.error == error_kind::invalid_arguments, "invalid: typed error");
    }

    void test_missing_required_operand() {
        fixture    ctx;
        auto const res = tool_exec::execute(
          ctx.make(),
          tool_call::call{.name = "read", .input = nlohmann::json::object(), .block = {}},
          ctx.context());
        check(!res.ok(), "missing: not ok");
        check(res.error == error_kind::invalid_arguments, "missing: typed error");
    }

    void test_background_is_unavailable() {
        auto const path = std::filesystem::temp_directory_path() / "dana_executor_bg.txt";
        std::ofstream(path) << "alpha\n";

        fixture                ctx;
        tool_exec::run_options opts;
        opts.background = true;
        auto const res  = tool_exec::execute(ctx.make(), read_call(path), ctx.context(), opts);

        check(!res.ok(), "background: not ok");
        check(res.error == error_kind::unavailable, "background: typed error");

        std::error_code ec;
        std::filesystem::remove(path, ec);
    }

    void test_content_is_bounded() {
        auto const path = std::filesystem::temp_directory_path() / "dana_executor_long.txt";
        std::ofstream(path) << "0123456789abcdefghijklmnopqrstuvwxyz\n";

        fixture                ctx;
        tool_exec::run_options opts;
        opts.max_content_bytes = 8;
        auto const res         = tool_exec::execute(ctx.make(), read_call(path), ctx.context(), opts);

        check(res.ok(), "bounded: the call still succeeds");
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
    test_content_is_bounded();

    if (failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("test_executor: all checks passed\n");
    return 0;
}
