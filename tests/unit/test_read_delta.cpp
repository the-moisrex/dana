// The read prompt's unchanged-file note: an agent loop that re-reads a file it
// already saw gets a one-line note instead of the body again. `run_sub_prompt`
// with `inherit_file_scope = false` is exactly how tool_exec invokes `read`, so
// the note is exercised the same way the loop hits it.
#include "../../runtime/facts.hpp"
#include "../../runtime/stage.hpp"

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

        [[nodiscard]] view make() {
            return view{.name = "test", .args = {}, .text = {}, .prior = prior, .env = env, .in = in};
        }
    };

    // A tool-style read of `path` (+ any extra args) with a fresh file scope, the
    // way `.ai.loop` calls it.
    std::string read_path(fixture& ctx, std::filesystem::path const& path, std::vector<std::string> extra = {}) {
        std::vector<std::string> argv{path.string()};
        argv.insert(argv.end(), extra.begin(), extra.end());
        text::string_views const args(argv);
        return run_sub_prompt(ctx.make(), "read", args, std::nullopt, nullptr, false).out;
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

    void test_partial_tail() {
        auto const path = std::filesystem::temp_directory_path() / "dana_read_delta_tail.txt";
        write_file(path, "one\ntwo\nthree\nfour\nfive\n");

        fixture ctx;

        // Read the first two lines, then a wider window: only the tail is new.
        auto const head = read_path(ctx, path, {"--head", "2"});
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
        auto const narrow = read_path(ctx, path, {"--head", "2"});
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
    test_partial_tail();
    test_changed_file_resets_coverage();

    if (failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("test_read_delta: all checks passed\n");
    return 0;
}
