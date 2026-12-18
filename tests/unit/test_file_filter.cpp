#include "../../runtime/facts.hpp"
#include "../../runtime/file_filter.hpp"
#include "../../runtime/stage.hpp"

#include <cstdio>
#include <filesystem>
#include <print>
#include <string>
#include <string_view>
#include <system_error>

using namespace dana;

namespace {

    int failures = 0;

    void check(bool cond, char const* what) {
        if (!cond) {
            std::println(stderr, "FAIL: {}", what);
            ++failures;
        }
    }

    void check_eq(std::string_view got, std::string_view want, char const* what) {
        if (got != want) {
            std::println(
              stderr,
              "FAIL: {}\n  got:  [{:.{}}]\n  want: [{:.{}}]",
              what,
              got.data(),
              static_cast<int>(got.size()),
              want.data(),
              static_cast<int>(want.size()));
            ++failures;
        }
    }

    // A repository-shaped scratch tree: src/, src/sub/, tests/, and a couple of
    // files, so a git-relative path and a scope-relative path differ.
    struct scratch {
        std::filesystem::path root;

        scratch() {
            root = std::filesystem::temp_directory_path() / "prompt-file-filter-test";
            std::filesystem::remove_all(root);
            std::filesystem::create_directories(root / "src" / "sub");
            std::filesystem::create_directories(root / "tests");
            for (auto const& rel : {"src/a.cpp", "src/b.test.cpp", "src/sub/c.cpp", "tests/t.cpp", "README.md"}) {
                std::FILE* f = std::fopen((root / rel).c_str(), "w");
                if (f) {
                    std::fputs("x\n", f);
                    std::fclose(f);
                }
            }
        }

        ~scratch() {
            std::error_code ec;
            std::filesystem::remove_all(root, ec);
        }
    };

    environment env_for(scratch const& s) {
        environment env;
        env.git_root = s.root;
        return env;
    }

    file_filter make(scratch const& s, std::string_view exclusions, std::string_view root = {}) {
        facts prior;
        if (!exclusions.empty()) {
            prior.set(fact_keys::excluded_files, exclusions);
        }
        if (!root.empty()) {
            prior.set(fact_keys::file_root, root);
        }
        return file_filter::from(prior, env_for(s));
    }

    file_filter make_included(scratch const& s, std::string_view includes, std::string_view exclusions = {}) {
        facts prior;
        if (!includes.empty()) {
            prior.set(fact_keys::included_files, includes);
        }
        if (!exclusions.empty()) {
            prior.set(fact_keys::excluded_files, exclusions);
        }
        return file_filter::from(prior, env_for(s));
    }

    void test_empty(scratch const& s) {
        auto const filter = make(s, "");
        check(filter.empty(), "an empty fact makes an empty filter");
        check(!filter.has_root(), "an empty fact has no scope");
        check(!filter.excluded(s.root / "src/a.cpp"), "nothing is excluded by an empty filter");
        check_eq(filter.exclude_fact({"x"}), "x\n", "exclude_fact adds a pattern");
    }

    void test_basename(scratch const& s) {
        auto const filter = make(s, "*.test.cpp\n");
        check(filter.excluded(s.root / "src/b.test.cpp"), "a basename glob excludes the file");
        check(!filter.excluded(s.root / "src/a.cpp"), "a basename glob leaves other files");
        check(!filter.excluded(s.root / "tests/t.cpp"), "a basename glob is not a substring match");
    }

    void test_path_pattern(scratch const& s) {
        auto const filter = make(s, "src/*\n");
        check(filter.excluded(s.root / "src/a.cpp"), "a git-relative path glob excludes its files");
        check(filter.excluded(s.root / "src/sub/c.cpp"), "`*` crosses `/`");
        check(!filter.excluded(s.root / "tests/t.cpp"), "a git-relative path glob leaves other trees");
    }

    void test_directory(scratch const& s) {
        auto const dir = make(s, "tests\n");
        check(dir.excluded(s.root / "tests/t.cpp"), "a bare directory name excludes its subtree");
        check(!dir.excluded(s.root / "src/a.cpp"), "a bare directory name leaves siblings");

        auto const trailing = make(s, "tests/\n");
        check(trailing.excluded(s.root / "tests/t.cpp"), "a trailing slash names a directory too");

        auto const nested = make(s, "sub\n");
        check(nested.excluded(s.root / "src/sub/c.cpp"), "a directory component anywhere matches");
    }

    void test_absolute(scratch const& s) {
        auto const filter = make(s, (s.root / "src/a.cpp").generic_string() + "\n");
        check(filter.excluded(s.root / "src/a.cpp"), "an absolute pattern matches");
        check(!filter.excluded(s.root / "src/b.test.cpp"), "an absolute pattern leaves siblings");
    }

    void test_scope(scratch const& s) {
        auto const filter = make(s, "", (s.root / "src").generic_string());
        check(filter.has_root(), "the scope fact sets the root");
        check_eq(filter.root().generic_string(), (s.root / "src").generic_string(), "the root is the absolute fact");

        // A relative argument resolves under the scope first.
        auto const resolved = filter.resolve(env_for(s), "a.cpp");
        check(resolved.has_value(), "a relative argument resolves under the scope");
        if (resolved) {
            check_eq(resolved->generic_string(), (s.root / "src/a.cpp").generic_string(), "and to the scoped path");
        }
    }

    void test_engine_flags(scratch const& s) {
        auto const filter = make(s, "*.test.cpp\ntests/\n");
        auto const globs  = filter.rg_globs();
        check(globs.size() == 2, "one ripgrep glob per exclusion");
        check_eq(globs[0], "!*.test.cpp", "a basename exclusion is a negated glob");
        check_eq(globs[1], "!tests/**", "a directory exclusion negates its subtree");

        auto const flags       = filter.grep_excludes();
        bool       has_exclude = false;
        for (auto const& flag : flags) {
            if (flag == "--exclude=*.test.cpp") {
                has_exclude = true;
            }
        }
        check(has_exclude, "the GNU grep fallback gets --exclude for a basename");
    }

    void test_union(scratch const& s) {
        auto const filter = make(s, "a\nb\n");
        check_eq(filter.exclude_fact({"c", "a"}), "a\nb\nc\n", "exclude_fact unions in order without duplicates");
        check_eq(filter.exclude_fact({}), "a\nb\n", "an empty addition keeps the prior patterns");
    }

    void test_includes(scratch const& s) {
        auto const filter = make_included(s, "src\n");
        check(filter.has_includes(), "an include group is present");
        check(filter.included(s.root / "src/a.cpp"), "a directory include matches its subtree");
        check(filter.included(s.root / "src/sub/c.cpp"), "a directory include matches nested files");
        check(!filter.included(s.root / "tests/t.cpp"), "a directory include leaves other trees");
        check(filter.selected(s.root / "src/a.cpp"), "an included file is selected");
        check(!filter.selected(s.root / "tests/t.cpp"), "an unincluded file is not selected");

        auto const glob = make_included(s, "*.cpp\n");
        check(glob.included(s.root / "tests/t.cpp"), "a basename glob include matches anywhere");
        check(!glob.included(s.root / "README.md"), "a basename glob include leaves other names");
    }

    void test_include_and(scratch const& s) {
        // Blank line separates AND groups: under src/ AND a *.cpp basename.
        auto const filter = make_included(s, "src\n\n*.cpp\n");
        check(filter.included(s.root / "src/a.cpp"), "a file matching every group is included");
        check(filter.included(s.root / "src/sub/c.cpp"), "nested files match every group too");
        check(!filter.included(s.root / "tests/t.cpp"), "a file outside one group is excluded");
        check(!filter.included(s.root / "src/notes.md"), "a file failing one group is excluded");
    }

    void test_selected(scratch const& s) {
        auto const filter = make_included(s, "src\n", "sub\n");
        check(filter.included(s.root / "src/sub/c.cpp"), "the include still matches");
        check(!filter.selected(s.root / "src/sub/c.cpp"), "an exclusion wins over an inclusion");
        check(filter.selected(s.root / "src/a.cpp"), "an included, unexcluded file is selected");
    }

    void test_with_and_fact(scratch const& s) {
        auto const base = make_included(s, "src\n");
        auto const more = base.with({"*.cpp"}, {"tests"});
        check(more.included(s.root / "src/a.cpp"), "with() adds another AND group");
        check(!more.included(s.root / "src/notes.md"), "the added group narrows the selection");
        check(more.excluded(s.root / "tests/t.cpp"), "with() merges exclusions");

        check_eq(base.include_fact({"*.cpp"}), "src\n\n*.cpp\n", "include_fact appends a new group");
        check_eq(base.include_fact({}), "src\n", "an empty addition keeps the prior groups");
        check_eq(more.without_includes().include_fact({}), "", "without_includes drops every group");
    }

    void test_include_engine_flags(scratch const& s) {
        auto const filter  = make_included(s, "src\n\n*.cpp\n");
        auto const globs   = filter.rg_includes();
        bool       has_src = false;
        bool       has_cpp = false;
        for (auto const& glob : globs) {
            has_src = has_src || glob == "src/**";
            has_cpp = has_cpp || glob == "*.cpp";
        }
        check(has_src, "a literal include becomes a subtree glob");
        check(has_cpp, "a wildcard include is passed through");

        auto const flags       = make_included(s, "*.cpp\n").grep_includes();
        bool       has_include = false;
        for (auto const& flag : flags) {
            has_include = has_include || flag == "--include=*.cpp";
        }
        check(has_include, "the GNU grep fallback gets --include for a basename");

        // A bare directory name is not expressible as --include, so the whole set
        // falls back to the in-process filter.
        check(make_included(s, "src\n").grep_includes().empty(),
              "a bare directory include suppresses the GNU grep flags");
    }

} // namespace

int main() {
    scratch s;
    test_empty(s);
    test_basename(s);
    test_path_pattern(s);
    test_directory(s);
    test_absolute(s);
    test_scope(s);
    test_engine_flags(s);
    test_union(s);
    test_includes(s);
    test_include_and(s);
    test_selected(s);
    test_with_and_fact(s);
    test_include_engine_flags(s);

    if (failures != 0) {
        std::println(stderr, "{} failure(s)", failures);
        return 1;
    }
    std::puts("file_filter: ok");
    return 0;
}
