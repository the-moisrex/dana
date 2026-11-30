// The `nolint` tool: it wraps the `edit` prompt to append the right clang-tidy
// suppression comment, so the placement logic (and the stale-file guard) is
// exercised through `run_sub_prompt` the way a tool call runs it.
#include "../../runtime/errors.hpp"
#include "../../runtime/facts.hpp"
#include "../../runtime/stage.hpp"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <initializer_list>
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

    std::optional<std::filesystem::path> resolve_existing(std::string_view wanted) {
        std::filesystem::path const path{std::string(wanted)};
        std::error_code             ec;
        if (std::filesystem::is_regular_file(path, ec)) {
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

    struct outcome {
        std::string out;
        std::string error;
    };

    outcome run_nolint(fixture& ctx, std::initializer_list<std::string_view> arguments) {
        std::vector<std::string> argv;
        argv.reserve(arguments.size());
        for (std::string_view const arg : arguments) {
            argv.emplace_back(arg);
        }
        text::string_views const args(argv);
        try {
            return {run_sub_prompt(ctx.make(), "nolint", args, std::nullopt, nullptr, false).out, {}};
        } catch (prompt_error const& err) {
            return {{}, err.what()};
        }
    }

    void write_file(std::filesystem::path const& path, std::string_view content) {
        std::ofstream(path) << content;
    }

    std::string read_file(std::filesystem::path const& path) {
        std::ifstream file(path);
        return std::string(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
    }

    std::filesystem::path temp_file(std::string_view name) {
        return std::filesystem::temp_directory_path() / std::string(name);
    }

    void test_line_suppression() {
        auto const        path = temp_file("dana_nolint_line.cpp");
        std::string const body = "int main() {\n    int retries = 5;\n    return retries;\n}\n";
        write_file(path, body);

        fixture    ctx;
        auto const result = run_nolint(ctx, {path.string(), "--line", "2", "--check", "readability-magic-numbers"});

        check(result.error.empty(), "line: does not raise");
        check_contains(result.out, "added NOLINT(readability-magic-numbers)", "line: reports the insertion");
        check_contains(read_file(path), "int retries = 5; // NOLINT(readability-magic-numbers)", "line: file updated");

        // A second call is a no-op, not a duplicate comment.
        auto const again = run_nolint(ctx, {path.string(), "--line", "2"});
        check(again.error.empty(), "no-op: does not raise");
        check_contains(again.out, "already carries a NOLINT comment", "no-op: says so");
        check(read_file(path).find("NOLINT") == read_file(path).rfind("NOLINT"), "no-op: only one NOLINT");

        std::error_code ec;
        std::filesystem::remove(path, ec);
    }

    void test_bare_and_checks_normalized() {
        auto const path = temp_file("dana_nolint_bare.cpp");
        write_file(path, "one\ntwo\nthree\n");

        fixture ctx;
        (void) run_nolint(ctx, {path.string(), "--line", "3", "--check", " a ,  b "});
        check_contains(read_file(path), "three // NOLINT(a, b)", "checks: values trimmed and joined");

        std::error_code ec;
        std::filesystem::remove(path, ec);
    }

    void test_range_suppression() {
        auto const        path = temp_file("dana_nolint_range.cpp");
        std::string const body = "void f() {\n    int a = 1;\n    int b = 2;\n    int c = 3;\n}\n";
        write_file(path, body);

        fixture    ctx;
        auto const result = run_nolint(ctx, {path.string(), "--line", "2", "--end", "4", "--check", "check-x"});

        check(result.error.empty(), "range: does not raise");
        check_contains(result.out, "wrapped", "range: reports the wrap");
        std::string const updated = read_file(path);
        check_contains(updated, "    // NOLINTBEGIN(check-x)\n    int a = 1;", "range: BEGIN before the first line");
        check_contains(updated, "    int c = 3;\n    // NOLINTEND(check-x)", "range: END after the last line");

        std::error_code ec;
        std::filesystem::remove(path, ec);
    }

    void test_bad_args() {
        fixture    ctx;
        auto const missing_line = run_nolint(ctx, {"whatever.cpp"});
        check(!missing_line.error.empty(), "args: --line is required");

        auto const missing_file = run_nolint(ctx, {"--line", "1"});
        check(!missing_file.error.empty(), "args: a file is required");
    }

} // namespace

int main() {
    test_line_suppression();
    test_bare_and_checks_normalized();
    test_range_suppression();
    test_bad_args();

    if (failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("test_nolint: all checks passed\n");
    return 0;
}
