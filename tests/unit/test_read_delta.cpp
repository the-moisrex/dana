// The read prompt's unchanged-file note: an agent loop that re-reads a file it
// already saw gets a one-line note instead of the body again. `run_sub_tool`
// with `inherit_file_scope = false` is exactly how tool_exec invokes `read`, so
// the note is exercised the same way the loop hits it.
#include "../../runtime/basic_context.hpp"
#include "../../runtime/facts.hpp"
#include "../../runtime/stage.hpp"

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

    // The dispatcher normally injects this; a unit test supplies the filesystem
    // fallback the real one uses for a plain path.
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
    };

    // A tool-style read of `path` (+ any extra args) with a fresh file scope, the
    // way `.ai.loop` calls it.
    std::string read_path(
      fixture&                     ctx,
      std::filesystem::path const& path,
      std::vector<std::string>     extra    = {},
      bool                         api_mode = false) {
        std::vector<std::string> argv{path.string()};
        argv.insert(argv.end(), extra.begin(), extra.end());
        text::string_views const args(argv);
        basic_context const
                   v("test", {}, ctx.prior, ctx.env, ctx.in, {}, 0, {}, nullptr, std::nullopt, access::all, api_mode);
        auto const child = run_sub_tool(v, "read", args, std::nullopt, nullptr, false);
        return std::string(child.out());
    }

    void write_file(std::filesystem::path const& path, std::string_view content, bool append = false) {
        std::ofstream file(path, append ? (std::ios::out | std::ios::app) : std::ios::out);
        file << content;
    }

    void test_unchanged_note() {
        auto const path = std::filesystem::temp_directory_path() / "dana_read_delta_test.txt";
        write_file(path, "alpha\nbeta\ngamma\n");

        fixture ctx;

        auto const first = read_path(ctx, path);
        check_contains(first, "Read file", "first read: header");
        check_contains(first, "1: alpha", "first read: body");

        auto const second = read_path(ctx, path);
        check_contains(second, "unchanged since the earlier read", "second read: delta note");
        check_not_contains(second, "1: alpha", "second read: no repeated body");

        auto const forced = read_path(ctx, path, {"--force"});
        check_contains(forced, "1: alpha", "forced read: body returns");

        // A change invalidates the record: the body comes back.
        write_file(path, "delta\n", true);
        auto const changed = read_path(ctx, path);
        check_contains(changed, "4: delta", "changed read: new body");

        std::error_code ec;
        std::filesystem::remove(path, ec);
    }

    void test_api_mode_framing() {
        auto const      dir  = std::filesystem::temp_directory_path() / "dana_read_api_framing";
        auto const      path = dir / "sample.txt";
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
        write_file(path, "alpha\nbeta\n");

        fixture ctx;

        auto const read = read_path(ctx, path, {}, true);
        check_contains(read, " lines=\"1-2\">", "api read: attributes on open tag");
        check_not_contains(read, "Read file ", "api read: inner header omitted");
        check_contains(read, "1: alpha", "api read: body kept");

        std::vector<std::string> const files_args{path.string()};
        basic_context const
          files_ctx("test", {}, ctx.prior, ctx.env, ctx.in, {}, 0, {}, nullptr, std::nullopt, access::all, true);
        auto const files_child =
          run_sub_tool(files_ctx, "files", text::string_views(files_args), std::nullopt, nullptr, false);
        auto const files_out = std::string(files_child.out());
        check_contains(files_out, "<file name=\"", "api files: open tag");
        check_contains(files_out, "sample.txt\">", "api files: open tag path");
        check_not_contains(files_out, "File ", "api files: inner header omitted");
        check_contains(files_out, "alpha", "api files: body kept");

        std::vector<std::string> const head_args{path.string(), "--input-head", "1"};
        auto const                     files_head_child =
          run_sub_tool(files_ctx, "files", text::string_views(head_args), std::nullopt, nullptr, false);
        auto const files_head = std::string(files_head_child.out());
        check_contains(files_head, "lines=\"1-1\">", "api files --head: lines attribute");
        check_not_contains(files_head, "(first 1 lines)", "api files --head: inner header omitted");

        std::vector<std::string> const grep_args{"alpha", dir.string()};
        auto const                     grep_child =
          run_sub_tool(files_ctx, "files.grep", text::string_views(grep_args), std::nullopt, nullptr, false);
        auto const grep_out = std::string(grep_child.out());
        check_contains(grep_out, "<file name=\"", "api files.grep: open tag");
        check_contains(grep_out, "sample.txt\">", "api files.grep: open tag path");
        check_not_contains(grep_out, "File ", "api files.grep: inner header omitted");
        check_contains(grep_out, "alpha", "api files.grep: body kept");

        std::filesystem::remove_all(dir, ec);
    }

    void test_partial_tail() {
        auto const path = std::filesystem::temp_directory_path() / "dana_read_delta_tail.txt";
        write_file(path, "one\ntwo\nthree\nfour\nfive\n");

        fixture ctx;

        // Read the first two lines, then a wider window: only the tail is new.
        auto const head = read_path(ctx, path, {"--input-head", "2"});
        check_contains(head, "2: two", "partial read: first window");

        auto const tail = read_path(ctx, path, {"--offset", "2"});
        check_contains(tail, "3: three", "partial read: tail body");

        std::error_code ec;
        std::filesystem::remove(path, ec);
    }

    // A changed file starts a new coverage: the old line range described other
    // content, so a later wider read must show the new tail instead of claiming
    // every line was already shown.
    void test_changed_file_resets_coverage() {
        auto const path = std::filesystem::temp_directory_path() / "dana_read_delta_reset.txt";
        write_file(path, "a\nb\nc\nd\ne\nf\n");

        fixture ctx;

        auto const wide = read_path(ctx, path);
        check_contains(wide, "6: f", "reset: the wide read covers the old file");

        write_file(path, "one\ntwo\nthree\nfour\n");
        auto const narrow = read_path(ctx, path, {"--input-head", "2"});
        check_contains(narrow, "2: two", "reset: the narrow read covers the new head");

        auto const again = read_path(ctx, path);
        check_contains(again, "3: three", "reset: the new tail is emitted");
        check_contains(again, "4: four", "reset: the new tail is complete");
        check_not_contains(again, "unchanged since the earlier read", "reset: not a false unchanged note");

        std::error_code ec;
        std::filesystem::remove(path, ec);
    }

} // namespace

int main() {
    test_unchanged_note();
    test_api_mode_framing();
    test_partial_tail();
    test_changed_file_resets_coverage();

    if (failures != 0) {
        std::println(stderr, "{} check(s) failed", failures);
        return 1;
    }
    std::println("test_read_delta: all checks passed");
    return 0;
}
