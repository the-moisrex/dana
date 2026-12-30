// The multi-language symbol index behind `.symbol`: the scanner, the on-disk cache
// (including an incremental rescan after a file changes), dependency/caller
// extraction, and the completion candidates. ctags is optional, so these tests
// only rely on the built-in scanner and never on a particular ctags version.
#include "../../core/strings.hpp"
#include "../../runtime/completion.hpp"
#include "../../runtime/stage.hpp"
#include "../../runtime/tool_registry.hpp"
#include "../../toolkit/symbol.hpp"
#include "../../toolkit/symbol_index.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <print>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <unistd.h>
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

    bool has_candidate(std::string_view text, std::string_view value) {
        std::string const body(text);
        std::string const bare{value};
        return body.starts_with(bare + "\t") || body.contains("\n" + bare + "\t") || body.contains("\n" + bare + "\n");
    }

    // True when `line` appears as a complete line, description included.
    bool has_line(std::string_view text, std::string_view line) {
        std::string const body(text);
        std::string const needle = "\n" + std::string(line) + "\n";
        return body.starts_with(std::string(line) + "\n") || body.contains(needle);
    }

    void write_file(std::filesystem::path const& path, std::string_view text) {
        std::filesystem::create_directories(path.parent_path());
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        out << text;
    }

    struct temp_tree {
        std::filesystem::path root;

        explicit temp_tree(std::string_view name)
          : root(std::filesystem::temp_directory_path() /
                 (std::string(name) + "-" + std::to_string(static_cast<long>(::getpid())))) {
            std::error_code ec;
            std::filesystem::remove_all(root, ec);
            std::filesystem::create_directories(root);
        }

        temp_tree(temp_tree const&)            = delete;
        temp_tree& operator=(temp_tree const&) = delete;
        temp_tree(temp_tree&&)                 = delete;
        temp_tree& operator=(temp_tree&&)      = delete;

        ~temp_tree() {
            std::error_code ec;
            std::filesystem::remove_all(root, ec);
        }
    };

    // Point the cache at the scratch tree so the real user cache is never touched.
    struct cache_scope {
        std::string saved;
        bool        had = false;

        explicit cache_scope(std::filesystem::path const& dir) {
            if (char const* previous = std::getenv("PROMPT_SYMBOL_CACHE_DIR"); previous != nullptr) {
                saved = previous;
                had   = true;
            }
            ::setenv("PROMPT_SYMBOL_CACHE_DIR", dir.c_str(), 1);
            toolkit::reset_symbol_index();
        }

        cache_scope(cache_scope const&)            = delete;
        cache_scope& operator=(cache_scope const&) = delete;
        cache_scope(cache_scope&&)                 = delete;
        cache_scope& operator=(cache_scope&&)      = delete;

        ~cache_scope() {
            if (had) {
                ::setenv("PROMPT_SYMBOL_CACHE_DIR", saved.c_str(), 1);
            } else {
                ::unsetenv("PROMPT_SYMBOL_CACHE_DIR");
            }
            toolkit::reset_symbol_index();
        }
    };

    // Prepend `dir` to PATH for the lifetime of the scope.
    struct path_scope {
        std::string saved;
        bool        had = false;

        explicit path_scope(std::filesystem::path const& dir) {
            if (char const* previous = std::getenv("PATH"); previous != nullptr) {
                saved = previous;
                had   = true;
            }
            std::string const value = dir.string() + ":" + (had ? saved : "");
            ::setenv("PATH", value.c_str(), 1);
        }

        path_scope(path_scope const&)            = delete;
        path_scope& operator=(path_scope const&) = delete;
        path_scope(path_scope&&)                 = delete;
        path_scope& operator=(path_scope&&)      = delete;

        ~path_scope() {
            if (had) {
                ::setenv("PATH", saved.c_str(), 1);
            } else {
                ::unsetenv("PATH");
            }
        }
    };

    void write_fixture(std::filesystem::path const& root) {
        write_file(root / "a.hpp",
                   "#pragma once\n"
                   "struct Widget {\n"
                   "    int size();\n"
                   "};\n");
        write_file(
          root / "a.cpp",
          "#include \"a.hpp\"\n"
          "\n"
          "int helper() {\n"
          "    return 1;\n"
          "}\n"
          "\n"
          "int Widget::size() {\n"
          "    return helper();\n"
          "}\n");
        write_file(root / "b.cpp",
                   "#include \"a.hpp\"\n"
                   "\n"
                   "int use_widget(Widget& widget) {\n"
                   "    return widget.size();\n"
                   "}\n");
    }

    bool has_symbol(std::vector<toolkit::symbol_entry> const& entries, std::string_view name) {
        return std::ranges::any_of(entries, [name](toolkit::symbol_entry const& entry) {
            return entry.name == name;
        });
    }

    // The scanner is the fallback source, and it records the closing line so the
    // dependency/caller range is known.
    void test_scanner_index(temp_tree const& tree) {
        cache_scope const cache(tree.root / "cache");
        write_fixture(tree.root);

        auto const& entries = toolkit::symbol_index(tree.root);
        check(has_symbol(entries, "Widget"), "index: the struct is found");
        check(has_symbol(entries, "helper"), "index: the free function is found");
        check(has_symbol(entries, "size"), "index: the member function is found");
        check(has_symbol(entries, "use_widget"), "index: the second file is scanned");

        auto const helper = toolkit::find_symbol("helper", tree.root);
        check(helper.has_value(), "index: find_symbol resolves a name");
        if (helper) {
            check(helper->path == "a.cpp", "index: paths are repository-relative");
            check(helper->line == 3, "index: the declaration line is recorded");
            check(helper->end_line >= helper->line, "index: the closing line is recorded");
        }

        auto const qualified = toolkit::find_symbol("Widget::size", tree.root);
        check(qualified.has_value(), "index: a qualified name resolves");
        if (qualified) {
            check(qualified->path == "a.cpp", "index: a qualified lookup prefers the definition");
            check(qualified->qualified_name == "Widget::size", "index: the qualified name is recorded");
        }
        auto const qualified_matches = toolkit::find_symbols("Widget::size", tree.root);
        check(qualified_matches.size() == 2, "index: qualified lookup finds declaration and definition");
        check(toolkit::find_symbols("Other::size", tree.root).empty(), "index: an unrelated qualifier does not match");

        check(!toolkit::find_symbol("no_such_symbol", tree.root).has_value(), "index: an unknown name is absent");
    }

    // The cache is written, and a changed file is the only thing rescanned.
    void test_cache_round_trip(temp_tree const& tree) {
        cache_scope const cache(tree.root / "cache");
        write_fixture(tree.root);

        auto const& first = toolkit::symbol_index(tree.root);
        check(has_symbol(first, "helper"), "cache: the initial index is built");

        bool            cache_exists = false;
        std::error_code ec;
        for (auto const& entry : std::filesystem::directory_iterator(tree.root / "cache", ec)) {
            if (entry.path().extension() == ".idx") {
                cache_exists = true;
            }
        }
        check(cache_exists, "cache: an .idx file is written");

        // A cache from an older scanner version must be rejected, not reused, so
        // stale or incomplete entries cannot survive an extractor change.
        for (auto const& entry : std::filesystem::directory_iterator(tree.root / "cache", ec)) {
            if (entry.path().extension() != ".idx") {
                continue;
            }
            std::ofstream out(entry.path(), std::ios::binary | std::ios::trunc);
            out << "prompt-symbol-index 5\n";
        }
        toolkit::reset_symbol_index();
        auto const& rebuilt = toolkit::symbol_index(tree.root);
        check(has_symbol(rebuilt, "helper") && has_symbol(rebuilt, "Widget"), "cache: an old header forces a rebuild");

        // A second lookup in a fresh process-memo state reads the cache and keeps
        // every symbol.
        toolkit::reset_symbol_index();
        auto const& reused = toolkit::symbol_index(tree.root);
        check(has_symbol(reused, "helper") && has_symbol(reused, "Widget"), "cache: a revalidation keeps the entries");

        // Change one file: the new symbol appears and the untouched files stay.
        write_file(
          tree.root / "b.cpp",
          "#include \"a.hpp\"\n"
          "\n"
          "int use_widget(Widget& widget) {\n"
          "    return widget.size();\n"
          "}\n"
          "\n"
          "int added_later() {\n"
          "    return 0;\n"
          "}\n");
        toolkit::reset_symbol_index();
        auto const& changed = toolkit::symbol_index(tree.root);
        check(has_symbol(changed, "added_later"), "cache: a changed file is rescanned");
        check(has_symbol(changed, "helper"), "cache: an unchanged file keeps its entries");
    }

    // Dependencies come from identifiers in the target's range, resolved against
    // the index; callers are the symbols enclosing a reference to the target.
    void test_dependencies_and_callers(temp_tree const& tree) {
        cache_scope const cache(tree.root / "cache");
        write_fixture(tree.root);

        auto const target = toolkit::find_symbol("use_widget", tree.root);
        check(target.has_value(), "graph: the target is indexed");
        if (target) {
            auto const deps = toolkit::dependencies(*target, tree.root);
            check(has_symbol(deps, "Widget"), "graph: a type used by the target is a dependency");
            check(has_symbol(deps, "size"), "graph: a member called by the target is a dependency");
            check(!has_symbol(deps, "use_widget"), "graph: the target is not its own dependency");
        }

        auto const helper = toolkit::find_symbol("helper", tree.root);
        check(helper.has_value(), "graph: the callee is indexed");
        if (helper) {
            auto const callers = toolkit::callers(*helper, tree.root);
            check(has_symbol(callers, "size"), "graph: the enclosing function is a caller");
            check(!has_symbol(callers, "helper"), "graph: a symbol is not its own caller");
        }
    }

    // Completion emits `name<TAB>path:line`, filters by prefix, and skips names
    // already typed.
    void test_completion(temp_tree const& tree) {
        cache_scope const cache(tree.root / "cache");
        write_fixture(tree.root);

        std::ostringstream                  out;
        std::vector<std::string_view> const prior;
        toolkit::complete_symbols("use", prior, tree.root, out);
        check(has_line(out.str(), "use_widget\tb.cpp:3"), "completion: a matching symbol carries its location");
        check(!out.str().contains("helper"), "completion: the prefix filters unrelated symbols");

        std::ostringstream                  typed;
        std::vector<std::string_view> const prior_typed{"use_widget"};
        toolkit::complete_symbols("use", prior_typed, tree.root, typed);
        check(typed.str().empty(), "completion: an already typed symbol is not offered again");
    }

    // A ctags run is merged with the scanner. The fake binary emits one tabbed
    // entry for the first file, which only ctags knows about.
    void test_ctags_merge(temp_tree const& tree) {
        cache_scope const cache(tree.root / "cache");
        write_fixture(tree.root);

        auto const bin = tree.root / "bin";
        write_file(
          bin / "ctags",
          "#!/bin/sh\n"
          "if [ \"$1\" = \"--version\" ]; then\n"
          "  echo 'fake ctags 1.0'\n"
          "  exit 0\n"
          "fi\n"
          "file=$(head -n 1)\n"
          "printf 'ctags_only\\t%s\\t1\\tfunction\\n' \"$file\"\n");
        std::error_code ec;
        std::filesystem::permissions(
          bin / "ctags",
          std::filesystem::perms::owner_exec | std::filesystem::perms::group_exec | std::filesystem::perms::others_exec,
          std::filesystem::perm_options::add,
          ec);

        path_scope const  path(bin);
        char const* const previous = std::getenv("PROMPT_SYMBOL_CTAGS");
        std::string const saved    = previous != nullptr ? previous : "";
        bool const        had      = previous != nullptr;
        ::setenv("PROMPT_SYMBOL_CTAGS", "1", 1);
        toolkit::reset_symbol_index();
        auto const& entries = toolkit::symbol_index(tree.root);
        check(has_symbol(entries, "ctags_only"), "ctags: an entry only ctags knows about is merged in when enabled");
        check(has_symbol(entries, "helper"), "ctags: the scanner's entries survive the merge");
        if (had) {
            ::setenv("PROMPT_SYMBOL_CTAGS", saved.c_str(), 1);
        } else {
            ::unsetenv("PROMPT_SYMBOL_CTAGS");
        }
        toolkit::reset_symbol_index();
    }

    void test_multi_language_index(temp_tree const& tree) {
        cache_scope const cache(tree.root / "cache");
        write_file(tree.root / "app.py",
                   "MAX = 3\n"
                   "class Greeter:\n"
                   "    pass\n"
                   "def greet(name):\n"
                   "    return name\n");
        write_file(tree.root / "app.js",
                   "export class Box {}\n"
                   "function hello() {}\n"
                   "const arrow = () => {};\n");
        write_file(tree.root / "lib.rs",
                   "struct Point { x: i32 }\n"
                   "fn add(a: i32) -> i32 { a }\n");
        write_file(tree.root / "main.go",
                   "package main\n"
                   "type Point struct { X int }\n"
                   "func add(a int) int { return a }\n");

        auto const& entries      = toolkit::symbol_index(tree.root);
        auto const  has_language = [&](std::string_view name, syntax::language_id language) {
            return std::ranges::any_of(entries, [&](toolkit::symbol_entry const& entry) {
                return entry.name == name && entry.language == language;
            });
        };
        check(has_language("Greeter", syntax::language_id::python), "multi: python class is indexed");
        check(has_language("greet", syntax::language_id::python), "multi: python function is indexed");
        check(has_language("MAX", syntax::language_id::python), "multi: python constant is indexed");
        check(has_language("Box", syntax::language_id::javascript), "multi: javascript class is indexed");
        check(has_language("hello", syntax::language_id::javascript), "multi: javascript function is indexed");
        check(has_language("Point", syntax::language_id::rust), "multi: rust struct is indexed");
        check(has_language("add", syntax::language_id::rust), "multi: rust function is indexed");
        check(has_language("Point", syntax::language_id::go), "multi: go type is indexed");
        check(has_language("add", syntax::language_id::go), "multi: go function is indexed");

        std::ostringstream                  completion;
        std::vector<std::string_view> const prior;
        toolkit::complete_symbols("gree", prior, tree.root, completion);
        check(has_line(completion.str(), "greet\tapp.py:4"), "multi: completion includes python symbols");

        toolkit::symbol_options options;
        options.root               = tree.root;
        options.engine             = toolkit::symbol_engine::tree_sitter;
        auto const check_expansion = [&](std::string_view name, std::string_view path, std::string_view needle) {
            auto const expanded = toolkit::expand_symbol(name, options);
            check(!expanded.parts.empty(), "multi: symbol expands from the index");
            auto const found = std::ranges::any_of(expanded.parts, [&](toolkit::expansion_part const& part) {
                return part.location.path == path && part.text.contains(needle);
            });
            check(found, "multi: expansion slices the declaration in the expected file");
        };
        check_expansion("greet", "app.py", "def greet");
        check_expansion("hello", "app.js", "function hello");
        check_expansion("add", "lib.rs", "fn add");
        check_expansion("add", "main.go", "func add");
    }

    // The `symbol` prompt registered a complete_fn and offers the `+` modifiers.
    void test_prompt_wiring(temp_tree const& tree) {
        auto const* symbol = find_tool("symbol");
        auto const* spp    = find_tool("spp");
        check(symbol != nullptr, "wiring: symbol is registered");
        check(symbol != nullptr && symbol == spp, "wiring: spp is an alias of symbol");
        if (symbol == nullptr || symbol->complete_fn == nullptr) {
            check(false, "wiring: symbol registered a complete_fn");
            return;
        }

        std::ostringstream       out;
        completion_request const request{.prefix = "+", .prior_args = {}, .git_root = tree.root};
        symbol->complete_fn(request, out);
        check(has_candidate(out.str(), "+deps"), "wiring: +deps is offered");
        check(has_candidate(out.str(), "+deps.all.outline"), "wiring: the outline variants are offered");
        check(has_candidate(out.str(), "+callers"), "wiring: +callers is offered");
        check(has_candidate(out.str(), "+file"), "wiring: +file is offered");

        std::ostringstream       empty;
        completion_request const bare{.prefix = "", .prior_args = {}, .git_root = tree.root};
        symbol->complete_fn(bare, empty);
        check(has_candidate(empty.str(), "+deps"), "wiring: the empty prefix offers modifiers");
        check(!empty.str().contains("use_widget"), "wiring: the empty prefix does not dump every symbol");
    }

} // namespace

int main() {
    temp_tree const tree("prompt-test-symbol-index");

    test_scanner_index(tree);
    test_cache_round_trip(tree);
    test_dependencies_and_callers(tree);
    test_completion(tree);
    test_ctags_merge(tree);
    test_multi_language_index(tree);
    test_prompt_wiring(tree);

    if (failures != 0) {
        std::println(stderr, "{} symbol-index test(s) failed", failures);
        return 1;
    }
    std::println("symbol-index tests passed");
    return 0;
}
