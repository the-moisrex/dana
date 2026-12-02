#include "../../core/git.hpp"

#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

using namespace dana;

namespace {

    int failures = 0;

    void check_paths(std::string_view diff, std::vector<std::string> const& want, char const* what) {
        auto const got = git::diff_paths(diff);
        if (got != want) {
            std::fprintf(stderr, "FAIL: %s\n  got:", what);
            for (auto const& path : got) {
                std::fprintf(stderr, " [%s]", path.c_str());
            }
            std::fprintf(stderr, "\n  want:");
            for (auto const& path : want) {
                std::fprintf(stderr, " [%s]", path.c_str());
            }
            std::fprintf(stderr, "\n");
            ++failures;
        }
    }

    void test_modified() {
        check_paths("diff --git a/foo.txt b/foo.txt\n--- a/foo.txt\n+++ b/foo.txt\n", {"foo.txt"}, "modified file");
    }

    void test_added() {
        check_paths("diff --git a/new.txt b/new.txt\n--- /dev/null\n+++ b/new.txt\n", {"new.txt"}, "added file");
    }

    void test_deleted() {
        check_paths("diff --git a/gone.txt b/gone.txt\n--- a/gone.txt\n+++ /dev/null\n", {"gone.txt"}, "deleted file");
    }

    void test_rename() {
        check_paths("diff --git a/old.txt b/new.txt\nsimilarity index 100%\nrename from old.txt\nrename to new.txt\n",
                    {"new.txt", "old.txt"},
                    "rename keeps both sides");
    }

    void test_quoted() {
        check_paths("diff --git \"a/foo bar.txt\" \"b/foo bar.txt\"\n", {"foo bar.txt"}, "quoted path");
    }

    void test_dedup() {
        check_paths(
          "diff --git a/foo.txt b/foo.txt\n--- a/foo.txt\n+++ b/foo.txt\n"
          "diff --git a/foo.txt b/foo.txt\n--- a/foo.txt\n+++ b/foo.txt\n",
          {"foo.txt"},
          "duplicate blocks are deduplicated");
    }

    void test_empty() {
        check_paths("", {}, "empty diff");
        check_paths("not a diff\n", {}, "non-diff text");
    }

    constexpr std::string_view kTwoDiffs =
      "diff --git a/sub/a.cpp b/sub/a.cpp\n--- a/sub/a.cpp\n+++ b/sub/a.cpp\n@@ -1 +1 @@\n-a\n+b\n"
      "diff --git a/top.cpp b/top.cpp\n--- a/top.cpp\n+++ b/top.cpp\n@@ -1 +1 @@\n-c\n+d\n";

    void test_filter_directory() {
        auto const only = git::filter_diff_by_path(kTwoDiffs, {"sub"}, {});
        check_paths(only, {"sub/a.cpp"}, "a literal --only directory keeps its subtree");

        auto const without = git::filter_diff_by_path(kTwoDiffs, {}, {"sub"});
        check_paths(without, {"top.cpp"}, "a literal --exclude directory drops its subtree");

        auto const component = git::filter_diff_by_path(kTwoDiffs, {"sub"}, {});
        check_paths(component, {"sub/a.cpp"}, "a bare directory name matches a path component");
    }

    void test_filter_predicate() {
        auto const kept = git::filter_diff(kTwoDiffs, [](std::string_view path) {
            return path == "top.cpp";
        });
        check_paths(kept, {"top.cpp"}, "filter_diff keeps only the blocks the predicate accepts");
    }

} // namespace

int main() {
    test_modified();
    test_added();
    test_deleted();
    test_rename();
    test_quoted();
    test_dedup();
    test_empty();
    test_filter_directory();
    test_filter_predicate();

    if (failures != 0) {
        std::fprintf(stderr, "%d test(s) failed\n", failures);
        return 1;
    }
    std::puts("test_git: ok");
    return 0;
}
