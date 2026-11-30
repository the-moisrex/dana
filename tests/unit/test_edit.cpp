// The edit prompt's harness-facing ergonomics: a no-op is a success (so an agent
// loop does not treat a harmless repeat as a failed edit), an ambiguous match
// names the lines, and a stale `--line` relocates instead of demanding a re-read.
// Driven through `run_sub_prompt` exactly like a tool call.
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

    struct fixture {
        facts        prior;
        environment  env;
        stdin_source in;

        [[nodiscard]] view make() {
            return view{.name = "test", .args = {}, .text = {}, .prior = prior, .env = env, .in = in};
        }
    };

    struct outcome {
        std::string out;
        std::string error;
    };

    outcome run_edit(fixture& ctx, std::initializer_list<std::string_view> arguments) {
        std::vector<std::string> argv;
        argv.reserve(arguments.size());
        for (std::string_view const arg : arguments) {
            argv.emplace_back(arg);
        }
        text::string_views const args(argv);
        try {
            return {run_sub_prompt(ctx.make(), "edit", args, std::nullopt, nullptr, false).out, {}};
        } catch (prompt_error const& err) {
            return {{}, err.what()};
        }
    }

    void write_file(std::filesystem::path const& path, std::string_view content) {
        std::ofstream(path) << content;
    }

    std::string read_file(std::filesystem::path const& path) {
        std::ifstream file(path);
        std::string   content((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
        return content;
    }

    std::filesystem::path temp_file(std::string_view name) {
        return std::filesystem::temp_directory_path() / std::string(name);
    }

    void test_noop_is_success() {
        auto const        path = temp_file("dana_edit_noop.txt");
        std::string const body = "alpha\nfoo\nomega\n";
        write_file(path, body);

        fixture    ctx;
        auto const result = run_edit(ctx, {path.string(), "--old", "foo", "--new", "foo"});

        check(result.error.empty(), "no-op: does not raise");
        check_contains(result.out, "No change", "no-op: says so");
        check(read_file(path) == body, "no-op: leaves the file alone");

        std::error_code ec;
        std::filesystem::remove(path, ec);
    }

    void test_ambiguous_names_lines() {
        auto const path = temp_file("dana_edit_ambiguous.txt");
        write_file(path, "alpha\nfoo one\nfoo two\nomega\n");

        fixture    ctx;
        auto const result = run_edit(ctx, {path.string(), "--old", "foo", "--new", "bar"});

        check(!result.error.empty(), "ambiguous: is an error");
        check_contains(result.error, "2, 3", "ambiguous: lists both match lines");

        std::error_code ec;
        std::filesystem::remove(path, ec);
    }

    void test_stale_line_relocates() {
        auto const path = temp_file("dana_edit_relocate.txt");
        write_file(path, "alpha\nfoo one\nfoo two\nomega\n");

        fixture    ctx;
        auto const result = run_edit(ctx, {path.string(), "--line", "99", "--expect", "foo one", "--new", "FOO ONE"});

        check(result.error.empty(), "relocate: succeeds");
        check_contains(result.out, "relocated line 99 -> 2", "relocate: reports the move");
        check_contains(result.out, "file now 4 lines", "relocate: reports the new line count");
        check_contains(read_file(path), "FOO ONE", "relocate: changed the right line");

        std::error_code ec;
        std::filesystem::remove(path, ec);
    }

    void test_past_eof_reports_count() {
        auto const path = temp_file("dana_edit_eof.txt");
        write_file(path, "alpha\nbeta\n");

        fixture    ctx;
        auto const result = run_edit(ctx, {path.string(), "--line", "99", "--new", "x"});

        check(!result.error.empty(), "past eof: is an error");
        check_contains(result.error, "2 lines", "past eof: reports the real line count");

        std::error_code ec;
        std::filesystem::remove(path, ec);
    }

} // namespace

int main() {
    test_noop_is_success();
    test_ambiguous_names_lines();
    test_stale_line_relocates();
    test_past_eof_reports_count();

    if (failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("test_edit: all checks passed\n");
    return 0;
}
