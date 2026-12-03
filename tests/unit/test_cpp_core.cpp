// The C++ Core Guidelines indexer and snippet analyzer, exercised on plain
// strings and a small fixture document. The `.cpp.core` CLI is covered by the
// ctest smoke in tests/CMakeLists.txt.
#include "../../cpp/analysis.hpp"
#include "../../cpp/guidelines.hpp"
#include "../../cpp/snippet.hpp"

#include <algorithm>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <string>
#include <string_view>
#include <unistd.h>
#include <vector>

namespace {

    using dana::cpp_core::analyze;
    using dana::cpp_core::extract_cpp_blocks;
    using dana::cpp_core::hit;
    using dana::cpp_core::index;
    using dana::cpp_core::load_or_build;
    using dana::cpp_core::parse;
    using dana::cpp_core::render_section;
    using dana::cpp_core::resolve;
    using dana::cpp_core::search;
    using dana::cpp_core::section;
    using dana::cpp_core::slugify;
    using dana::cpp_core::token;
    using dana::cpp_core::tokenize;
    using dana::cpp_core::tokenize_fallback;

    int failures = 0;

    void check(bool cond, char const* what) {
        if (!cond) {
            std::fprintf(stderr, "FAIL: %s\n", what);
            ++failures;
        }
    }

    void check_eq(std::string_view got, std::string_view want, char const* what) {
        if (got != want) {
            std::fprintf(
              stderr,
              "FAIL: %s\n  got:  [%.*s]\n  want: [%.*s]\n",
              what,
              static_cast<int>(got.size()),
              got.data(),
              static_cast<int>(want.size()),
              want.data());
            ++failures;
        }
    }

    std::string_view const kDocument = R"EOF(# C++ Core Guidelines

## <a name="philosophy"></a>P: Philosophy

### <a name="ri-pre"></a>I.5: State preconditions (if any)

Reason: Preconditions should be stated.

### <a name="ri-expects"></a>I.6: Prefer `Expects()` for expressing preconditions

Use it.

## <a name="resource"></a>R: Resource management

### <a name="r-alloc"></a>R.11: Avoid calling `new` and `delete` explicitly

Reason: Avoid leaks.

### <a name="r-scoped"></a>R.5: Prefer scoped objects, don't heap-allocate unnecessarily

Reason: Scoped objects are simpler.

### <a name="r-owner"></a>R.20: Use `unique_ptr` or `shared_ptr` to represent ownership

Reason: Ownership.

## <a name="expr"></a>ES: Expressions and statements

### <a name="res-casts"></a>ES.48: Avoid casts

Reason: Casts are dangerous.
)EOF";

    std::filesystem::path scratch_dir() {
        auto dir = std::filesystem::temp_directory_path() / ("prompt-cpp-core-test-" + std::to_string(::getpid()));
        std::filesystem::remove_all(dir);
        std::filesystem::create_directories(dir);
        return dir;
    }

    void write_file(std::filesystem::path const& path, std::string_view text) {
        std::filesystem::create_directories(path.parent_path());
        std::ofstream out(path, std::ios::binary);
        out << text;
    }

    section const* find_key(index const& idx, std::string_view key) {
        for (auto const& row : idx.rows) {
            if (row.key == key) {
                return &row;
            }
        }
        return nullptr;
    }

    void test_slugify() {
        check_eq(slugify("State preconditions (if any)"), "state-preconditions-if-any", "slugify: words");
        check_eq(slugify("I.5"), "i-5", "slugify: rule key");
        check_eq(slugify("---"), "section", "slugify: empty fallback");
    }

    void test_parse_and_aliases() {
        auto const idx = parse(kDocument);
        check(idx.rows.size() == 10, "parse: every heading is a row");

        auto const* rule = find_key(idx, "I.5");
        check(rule != nullptr, "parse: I.5 exists");
        if (rule == nullptr) {
            return;
        }
        check_eq(rule->slug, "i-5", "parse: primary slug");
        check_eq(rule->anchor, "ri-pre", "parse: anchor");
        check_eq(rule->title, "I.5: State preconditions (if any)", "parse: title");
        check(rule->aliases.size() >= 2, "parse: aliases generated");
        check(std::ranges::find(rule->aliases, std::string_view{"state-preconditions"}) != rule->aliases.end(),
              "parse: short title alias");
        check(std::ranges::find(rule->aliases, std::string_view{"ri-pre"}) != rule->aliases.end(),
              "parse: anchor alias");

        section const* section_row = nullptr;
        for (auto const& row : idx.rows) {
            if (row.depth == 2) {
                section_row = &row;
                break;
            }
        }
        check(section_row != nullptr, "parse: non-rule heading exists");
        if (section_row != nullptr) {
            check(section_row->slug.find('/') != std::string::npos, "parse: non-rule slug is parent-prefixed");
        }
    }

    void test_resolve() {
        auto const idx = parse(kDocument);

        auto const by_slug = resolve(idx, "state-preconditions");
        check(by_slug.size() == 1 && by_slug.front()->key == "I.5", "resolve: short title slug");

        auto const by_key = resolve(idx, "I.5");
        check(by_key.size() == 1 && by_key.front()->key == "I.5", "resolve: rule key");

        auto const by_anchor = resolve(idx, "ri-pre");
        check(by_anchor.size() == 1 && by_anchor.front()->key == "I.5", "resolve: anchor");

        auto const by_title = resolve(idx, "State preconditions");
        check(!by_title.empty() && by_title.front()->key == "I.5", "resolve: title");

        auto const by_prefix = resolve(idx, "state-pre");
        check(!by_prefix.empty() && by_prefix.front()->key == "I.5", "resolve: prefix");

        check(resolve(idx, "").empty(), "resolve: empty query");
    }

    void test_search() {
        auto const idx   = parse(kDocument);
        auto const terms = std::vector<std::string_view>{"ownership"};
        auto const rows  = search(idx, kDocument, terms, 5);
        check(rows.size() == 1 && rows.front()->key == "R.20", "search: body term");

        auto const none = search(idx, kDocument, std::vector<std::string_view>{"no-such-word"}, 5);
        check(none.empty(), "search: no match");
    }

    void test_render_section() {
        auto const  idx = parse(kDocument);
        auto const* r   = find_key(idx, "I.5");
        check(r != nullptr, "render: I.5 exists");
        if (r == nullptr) {
            return;
        }
        auto const text = render_section(kDocument, *r, false);
        check(text.starts_with("### <a name=\"ri-pre\"></a>I.5:"), "render: whole subtree starts at heading");
        check(text.find("Reason: Preconditions should be stated.") != std::string::npos, "render: body included");

        auto const body = render_section(kDocument, *r, true);
        check(!body.starts_with("###"), "render: body-only excludes the heading");
    }

    void test_extract_spp_block() {
        std::string_view const text   = R"EOF(Symbol: f
File: src/f.cpp:12
```cpp
   12: void f() {
   13:     auto p = new int(3);
   14:     delete p;
   15: }
```
)EOF";
        auto const             blocks = extract_cpp_blocks(text);
        check(blocks.size() == 1, "extract: one cpp fence");
        if (blocks.empty()) {
            return;
        }
        check_eq(blocks.front().label, "src/f.cpp", "extract: file label");
        check(blocks.front().first_line == 12, "extract: first line from .spp prefix");
        check(blocks.front().code.find("   12:") == std::string::npos, "extract: line prefix stripped");
        check(blocks.front().code.find("new int") != std::string::npos, "extract: code kept");
    }

    void test_extract_untagged_and_plain() {
        auto const tagged = extract_cpp_blocks("```\nauto x = 1;\n```\n");
        check(tagged.size() == 1, "extract: untagged fence fallback");
        check(tagged.front().first_line == 1, "extract: untagged starts at line 1");

        auto const plain = extract_cpp_blocks("auto y = 2;\n");
        check(plain.size() == 1, "extract: plain text is one block");
        check_eq(plain.front().code, "auto y = 2;\n", "extract: plain text preserved");
    }

    void test_tokenize() {
        auto const tokens      = tokenize("// new in a comment\nconst char* s = \"delete\";\nauto p = new int(3);\n");
        bool       saw_new     = false;
        bool       saw_comment = false;
        bool       saw_literal = false;
        for (auto const& token : tokens) {
            saw_new     = saw_new || token.text == "new";
            saw_comment = saw_comment || token.text == "//";
            saw_literal = saw_literal || token.text == "delete";
        }
        check(saw_new, "tokenize: code token present");
        check(!saw_comment, "tokenize: comments skipped");
        check(!saw_literal, "tokenize: literals skipped");
    }

    void test_analyze() {
        auto const idx    = parse(kDocument);
        auto const blocks = extract_cpp_blocks("```cpp\nvoid f() {\n    auto p = new int(3);\n    delete p;\n}\n```\n");
        auto const hits   = analyze(idx, blocks);

        bool saw_r11 = false;
        bool saw_r5  = false;
        for (auto const& hit : hits) {
            saw_r11 = saw_r11 || hit.rule->key == "R.11";
            saw_r5  = saw_r5 || hit.rule->key == "R.5";
        }
        check(saw_r11, "analyze: new/delete maps to R.11");
        check(saw_r5, "analyze: new then delete maps to R.5");
    }

    std::string rule_document(std::initializer_list<std::string_view> keys) {
        std::string document = "# C++ Core Guidelines\n\n";
        for (auto const key : keys) {
            document += "### <a name=\"test\"></a>";
            document += key;
            document += ": Test rule\n\nReason: test.\n\n";
        }
        return document;
    }

    bool has_rule(std::vector<hit> const& hits, std::string_view key) {
        return std::ranges::any_of(hits, [&](hit const& value) {
            return value.rule->key == key;
        });
    }

    bool has_reason(std::vector<hit> const& hits, std::string_view key, std::string_view needle) {
        for (auto const& value : hits) {
            if (value.rule->key != key) {
                continue;
            }
            for (auto const& item : value.items) {
                if (item.reason.find(needle) != std::string::npos) {
                    return true;
                }
            }
        }
        return false;
    }

    void test_delete_array_correlation() {
        auto const idx = parse(rule_document({"R.5", "R.11", "ES.60", "ES.61"}));

        auto const matching = analyze(idx, extract_cpp_blocks("```cpp\nauto p = new int[3];\ndelete[] p;\n```\n"));
        check(has_rule(matching, "R.5"), "delete[]: matching array delete correlates with new[]");

        auto const spaced = analyze(idx, extract_cpp_blocks("```cpp\nauto p = new int[3];\ndelete [] p;\n```\n"));
        check(has_rule(spaced, "R.5"), "delete []: spaced array delete correlates with new[]");

        auto const mismatched = analyze(idx, extract_cpp_blocks("```cpp\nauto p = new int[3];\ndelete p;\n```\n"));
        check(has_rule(mismatched, "ES.61"), "delete: scalar delete on new[] is reported");
    }

    void test_allocation_scopes() {
        auto const idx = parse(rule_document({"R.5", "R.11", "ES.60", "ES.61"}));

        auto const sibling = analyze(idx, extract_cpp_blocks("```cpp\n{ auto p = new int(1); }\n{ delete p; }\n```\n"));
        check(!has_reason(sibling, "R.5", "also appears after delete"),
              "scope: sibling-scope delete does not correlate");

        auto const outer = analyze(idx, extract_cpp_blocks("```cpp\nauto p = new int(1);\n{ delete p; }\n```\n"));
        check(has_reason(outer, "R.5", "also appears after delete"),
              "scope: outer allocation correlates with inner delete");

        auto const shadowed =
          analyze(idx, extract_cpp_blocks("```cpp\nauto p = new int(1);\n{ auto p = new int(2); delete p; }\n```\n"));
        check(has_reason(shadowed, "R.5", "also appears after delete"),
              "scope: shadowed allocation correlates with its delete");

        auto const direct = analyze(idx, extract_cpp_blocks("```cpp\nauto p(new int[3]);\ndelete p;\n```\n"));
        check(has_reason(direct, "ES.61", "other form"),
              "scope: direct-initialized array allocation correlates with delete");

        auto const braced = analyze(idx, extract_cpp_blocks("```cpp\nauto p{new int(1)};\ndelete p;\n```\n"));
        check(has_reason(braced, "R.5", "also appears after delete"),
              "scope: braced-init allocation correlates with delete");
    }

    void test_fallback_preprocessor() {
        auto const tokens  = tokenize_fallback("#if 0\nnew int(1);\n#endif\nint x = 1;\n");
        bool       saw_new = false;
        bool       saw_int = false;
        for (auto const& token : tokens) {
            saw_new = saw_new || token.text == "new";
            saw_int = saw_int || token.text == "int";
        }
        check(!saw_new, "fallback: #if 0 body is skipped");
        check(saw_int, "fallback: active code after #endif is kept");

        auto const kept = tokenize_fallback("#if 1\nnew int(1);\n#endif\n");
        check(std::ranges::any_of(kept,
                                  [](token const& value) {
                                      return value.text == "new";
                                  }),
              "fallback: #if 1 body is kept");

        auto const has_token = [](std::vector<token> const& values, std::string_view wanted) {
            return std::ranges::any_of(values, [&](token const& value) {
                return value.text == wanted;
            });
        };

        auto const unknown_else = tokenize_fallback("#ifdef X\nnew int(1);\n#else\ndelete p;\n#endif\n");
        check(has_token(unknown_else, "new") && has_token(unknown_else, "delete"),
              "fallback: unknown #ifdef keeps the #else branch");

        auto const unknown_elif = tokenize_fallback("#ifdef X\nnew int(1);\n#elif 0\ndelete p;\n#endif\n");
        check(has_token(unknown_elif, "new") && !has_token(unknown_elif, "delete"),
              "fallback: unknown #ifdef still evaluates a known-false #elif");

        auto const taken_elif = tokenize_fallback("#if 1\nnew int(1);\n#elif X\ndelete p;\n#endif\n");
        check(has_token(taken_elif, "new") && !has_token(taken_elif, "delete"),
              "fallback: a taken #if disables an unknown #elif");
    }

    void test_magic_constants() {
        auto const idx           = parse(rule_document({"ES.45"}));
        auto const check_literal = [&](std::string_view literal, bool expected) {
            std::string code         = "```cpp\nint x = ";
            code                    += literal;
            code                    += ";\n```\n";
            auto const        hits   = analyze(idx, extract_cpp_blocks(code));
            std::string const label  = "magic: " + std::string(literal);
            check(has_rule(hits, "ES.45") == expected, label.c_str());
        };

        check_literal("0", false);
        check_literal("2", false);
        check_literal("3", true);
        check_literal("1.5", false);
        check_literal("2.5", true);
        check_literal("1e9", true);
        check_literal("0xFF", true);
        check_literal("0x1", false);
        check_literal("0b1010", true);
        check_literal("1'000", true);
    }

    void test_es9_declaration_context() {
        auto const idx = parse(rule_document({"ES.9", "NL.9"}));

        auto const declaration = analyze(idx, extract_cpp_blocks("```cpp\nconstexpr int MAX = 10;\n```\n"));
        check(has_rule(declaration, "ES.9"), "ES.9: ALL_CAPS declaration is flagged");
        check(has_rule(declaration, "NL.9"), "NL.9: ALL_CAPS declaration is flagged");

        auto const macro_use = analyze(idx, extract_cpp_blocks("```cpp\nint x = INT_MAX;\n```\n"));
        check(!has_rule(macro_use, "ES.9"), "ES.9: ALL_CAPS macro use is not flagged");
        check(!has_rule(macro_use, "NL.9"), "NL.9: ALL_CAPS macro use is not flagged");
    }

    void test_for_body_with_call() {
        auto const idx = parse(rule_document({"ES.71"}));
        auto const hits =
          analyze(idx, extract_cpp_blocks("```cpp\nfor (int i = 0; i < n; ++i) { a[i] = f(i); }\n```\n"));
        check(has_rule(hits, "ES.71"), "ES.71: indexed loop with a call in the body is detected");
    }

    void test_statement_is_not_global() {
        auto const idx  = parse(rule_document({"I.2", "R.6"}));
        auto const hits = analyze(idx, extract_cpp_blocks("```cpp\nint x = 1;\n```\n"));
        check(!has_rule(hits, "I.2"), "AST: a bare statement is not a global variable");
        check(!has_rule(hits, "R.6"), "AST: a bare statement is not a global variable");
    }

    void test_undeclared_initializer() {
        auto const idx  = parse(rule_document({"ES.20", "ES.22"}));
        auto const hits = analyze(idx, extract_cpp_blocks("```cpp\nint x = INT_MAX;\n```\n"));
        check(!has_rule(hits, "ES.20"), "AST: an undeclared initializer still counts as initialized");
        check(!has_rule(hits, "ES.22"), "AST: an undeclared initializer still counts as initialized");
    }

    void test_invalid_utf8() {
        std::string document(kDocument);
        document.push_back(static_cast<char>(0xFF));
        bool threw = false;
        try {
            (void) parse(document);
        } catch (std::exception const&) {
            threw = true;
        }
        check(threw, "parse: invalid UTF-8 is rejected");
    }

    void test_more_rules() {
        auto const idx = parse(rule_document(
          {"ES.71",
           "ES.74",
           "ES.79",
           "ES.76",
           "T.43",
           "Enum.3",
           "SF.6",
           "ES.30",
           "ES.31",
           "SL.io.50",
           "C.90",
           "SL.con.4",
           "ES.45",
           "ES.9",
           "NL.9"}));

        auto const loop = analyze(idx, extract_cpp_blocks("```cpp\nfor (int i = 0; i < n; ++i) { a[i] = 0; }\n```\n"));
        check(has_rule(loop, "ES.71"), "rules: index loop maps to ES.71");

        auto const switch_hit = analyze(idx, extract_cpp_blocks("```cpp\nswitch (x) { case 1: break; }\n```\n"));
        check(has_rule(switch_hit, "ES.79"), "rules: switch without default maps to ES.79");

        auto const misc = analyze(
          idx,
          extract_cpp_blocks("```cpp\ntypedef int myint;\nenum E { A };\nusing namespace std;\n"
                             "#define MAX 10\nstd::cout << std::endl;\nmemcpy(a, b, n);\n"
                             "int magic = 42;\n```\n"));
        check(has_rule(misc, "T.43"), "rules: typedef maps to T.43");
        check(has_rule(misc, "Enum.3"), "rules: plain enum maps to Enum.3");
        check(has_rule(misc, "SF.6"), "rules: using namespace maps to SF.6");
        check(has_rule(misc, "ES.30"), "rules: #define maps to ES.30");
        check(has_rule(misc, "ES.31"), "rules: #define maps to ES.31");
        check(has_rule(misc, "SL.io.50"), "rules: std::endl maps to SL.io.50");
        check(has_rule(misc, "C.90"), "rules: memcpy maps to C.90");
        check(has_rule(misc, "SL.con.4"), "rules: memcpy maps to SL.con.4");
        check(has_rule(misc, "ES.45"), "rules: magic constant maps to ES.45");
    }

    void test_title_token_fallback() {
        std::string_view const document = R"EOF(# C++ Core Guidelines

### <a name="x"></a>SF.10: Avoid dependencies on implicitly `#include`d names

Reason: test.

### <a name="y"></a>NL.99: Prefer `std::string_view` for read-only strings

Reason: test.
)EOF";
        auto const             idx      = parse(document);

        auto const includes = analyze(idx, extract_cpp_blocks("```cpp\n#include <vector>\n```\n"));
        check(has_rule(includes, "SF.10"), "fallback: backticked #include in a title matches");

        auto const constants = analyze(idx, extract_cpp_blocks("```cpp\nstd::string_view s = \"x\";\n```\n"));
        check(has_rule(constants, "NL.99"), "fallback: backticked std::string_view in a title matches");
    }

    void test_prose_is_not_code() {
        check(extract_cpp_blocks("Additional C++ symbol context:\n\nSymbol: slugify\n(no expansion found)\n").empty(),
              "extract: symbol prose is not treated as code");
        check(extract_cpp_blocks("بسم الله الرحمن الرحیم\nاین یک یادداشت است.\n").empty(),
              "extract: a Persian note is not treated as code");
        check(!extract_cpp_blocks("int x = 1;\n").empty(), "extract: raw C++ without a fence is still analyzed");
    }

    void test_cache_roundtrip() {
        auto const dir    = scratch_dir();
        auto const source = dir / "Guidelines.md";
        auto const cache  = dir / "index.cgidx";
        write_file(source, kDocument);

        auto const first = load_or_build(source, kDocument, cache, false, false);
        check(std::filesystem::is_regular_file(cache), "cache: file written");
        check(first.rows.size() == 10, "cache: first build");

        auto const second = load_or_build(source, kDocument, cache, false, false);
        check(second.rows.size() == first.rows.size(), "cache: loaded row count");
        check(second.digest == first.digest, "cache: digest preserved");
        check(find_key(second, "I.5") != nullptr, "cache: aliases recomputed");
    }

} // namespace

int main() {
    try {
        test_slugify();
        test_parse_and_aliases();
        test_resolve();
        test_search();
        test_render_section();
        test_extract_spp_block();
        test_extract_untagged_and_plain();
        test_tokenize();
        test_analyze();
        test_delete_array_correlation();
        test_allocation_scopes();
        test_fallback_preprocessor();
        test_invalid_utf8();
        test_more_rules();
        test_magic_constants();
        test_es9_declaration_context();
        test_for_body_with_call();
        test_statement_is_not_global();
        test_undeclared_initializer();
        test_title_token_fallback();
        test_prose_is_not_code();
        test_cache_roundtrip();
    } catch (std::exception const& error) {
        std::fprintf(stderr, "FAIL: unexpected exception: %s\n", error.what());
        return 1;
    }

    if (failures == 0) {
        std::printf("all cpp.core tests passed\n");
        return 0;
    }
    std::fprintf(stderr, "%d cpp.core test(s) failed\n", failures);
    return 1;
}
