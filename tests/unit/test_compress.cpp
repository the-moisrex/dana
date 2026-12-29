// The compression engine and its units, exercised on plain strings: the
// compressors only ever see a `region`, so no fixture needs a real file. The
// prompt-level CLI (`.compress`, `.compress.list`, `.project`) is covered by the
// ctest smokes in tests/CMakeLists.txt.
#include "../../compress/compress.hpp"
#include "../../compress/cpp_scan.hpp"
#include "../../runtime/signals.hpp"

#include <cstdio>
#include <exception>
#include <format>
#include <print>
#include <string>
#include <string_view>
#include <vector>

namespace compress = dana::compress;
namespace signals  = dana::signals;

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

    void check_contains(std::string_view haystack, std::string_view needle, char const* what) {
        if (!haystack.contains(needle)) {
            std::println(stderr, "FAIL: {} (missing [{:.{}}])", what, needle.data(), static_cast<int>(needle.size()));
            ++failures;
        }
    }

    void check_absent(std::string_view haystack, std::string_view needle, char const* what) {
        if (haystack.contains(needle)) {
            std::println(stderr,
                         "FAIL: {} (unexpected [{:.{}}])",
                         what,
                         needle.data(),
                         static_cast<int>(needle.size()));
            ++failures;
        }
    }

    // Empty signals/options, named so `readability-trailing-comma` does not misread
    // an inline `{}` argument followed by a comma as a trailing comma.
    compress::signals const no_signals{};
    compress::options const no_options{};

    compress::outcome run(std::string_view name, compress::region const& r, compress::signals const& s = no_signals) {
        compress::compressor const* unit = compress::find_compressor(name);
        check(unit != nullptr, "compressor is registered");
        return unit != nullptr ? unit->compress(r, s) : compress::outcome{};
    }

    // -- signals ----------------------------------------------------------------

    void test_signals() {
        auto const failed = signals::failed_tests("[  FAILED  ] Math.Divides\n[  FAILED  ] Math.Adds\n");
        check(failed.size() == 2, "two failed tests");
        check(failed.size() == 2 && failed[0] == "Math.Divides", "failed tests keep source order");

        auto const focus = signals::extract_focus("a.cpp:12:5: error: boom\nFile \"b.py\", line 7\n");
        check(focus.size() == 2, "two error sites");
        check(focus.size() == 2 && focus[0] == "a.cpp:12", "compiler error site");
        check(focus.size() == 2 && focus[1] == "b.py:7", "python traceback site");

        auto const joined = signals::join_focus(focus);
        check_eq(joined, "a.cpp:12\nb.py:7", "join_focus");
        check(signals::parse_focus(joined) == focus, "parse_focus round-trips join_focus");

        check(signals::looks_like_failure("[  FAILED  ] x"), "looks_like_failure positive");
        check(!signals::looks_like_failure("all good"), "looks_like_failure negative");
        check_eq(signals::to_string(signals::intent_from("fix")), "fix", "intent round-trip");
        check(signals::intent_from("nonsense") == signals::intent::general, "unknown intent is general");
    }

    // -- cpp.symbols ------------------------------------------------------------

    void test_cpp_symbols() {
        compress::region r;
        r.path = "a.cpp";
        r.lang = "cpp";
        r.text =
          "#include <vector>\n"
          "\n"
          "// Adds two numbers.\n"
          "int add(int a, int b) {\n"
          "    return a + b;\n"
          "}\n"
          "\n"
          "std::vector<int> make(int n) {\n"
          "    std::vector<int> out;\n"
          "    out.push_back(n);\n"
          "    return out;\n"
          "}\n";

        auto const o = run("cpp.symbols", r);
        check(o.changed, "cpp.symbols changed");
        check_contains(o.markdown, "int add(int a, int b)", "cpp.symbols keeps the signature");
        check_absent(o.markdown, "return a + b", "cpp.symbols elides the body");
        check_contains(o.legend, "cpp.symbols", "cpp.symbols legend names the unit");
    }

    // -- cpp scanner ------------------------------------------------------------

    void test_cpp_render() {
        std::string const src =
          "#include <vector>\n"
          "#include \"local.hpp\"\n"
          "\n"
          "// Adds two numbers.\n"
          "int add(int a, int b) {\n"
          "    return a + b;\n"
          "}\n"
          "\n"
          "struct [[nodiscard]] holder {\n"
          "    int a = 0; // trailing a\n"
          "    // doc for b\n"
          "    int b = 0;\n"
          "};\n";

        auto const scanned  = compress::cpp::scan(src);
        auto const rendered = compress::cpp::render(scanned, 1);

        check_absent(rendered, "#include <vector>", "system includes are not echoed");
        check_contains(rendered, "#include \"local.hpp\"", "quoted includes stay");
        check_contains(rendered, "// Adds two numbers.", "doc comments keep their comment marker");
        check_contains(rendered, "// doc for b", "leading doc comment rendered");
        check_absent(rendered, "trailing a", "trailing comment is not a doc");
        check_contains(rendered, "struct [[nodiscard]] holder", "attribute stays in the signature");

        bool named = false;
        for (auto const& sym : scanned.symbols) {
            if (sym.kind == "struct") {
                named = sym.name == "holder";
            }
        }
        check(named, "attribute before the struct name is skipped");

        compress::region only_system;
        only_system.path = "pch.hpp";
        only_system.lang = "cpp";
        only_system.text = "#include <vector>\n#include <map>\n";
        check(!run("cpp.symbols", only_system).changed, "a file of only system includes is left alone");
    }

    void test_cpp_tree_sitter_features() {
        std::string const src =
          "#include <vector>\n"
          "#define TWICE(x) \\\n"
          "  ((x) * 2)\n"
          "\n"
          "// Box documentation.\n"
          "template <typename T>\n"
          "class Box {\n"
          "public:\n"
          "    // Returns the value.\n"
          "    T get() const { return value_; }\n"
          "private:\n"
          "    T value_{};\n"
          "};\n"
          "\n"
          "namespace outer {\n"
          "namespace inner {\n"
          "enum class Color : int { Red, Green };\n"
          "struct Point { int x; int y; };\n"
          "} // namespace inner\n"
          "} // namespace outer\n"
          "\n"
          "namespace a::b {\n"
          "template <typename T>\n"
          "concept Addable = requires(T value) { value + value; };\n"
          "using Alias = int;\n"
          "extern \"C\" {\n"
          "int c_func(int x);\n"
          "}\n"
          "}\n"
          "\n"
          "// Adds two values.\n"
          "template <typename T>\n"
          "T add(T a, T b) {\n"
          "    return a + b;\n"
          "}\n";

        auto const scanned = compress::cpp::scan(src);
        check(scanned.includes.size() == 1 && scanned.includes[0] == "#include <vector>", "tree-sitter keeps includes");
        check(scanned.macros.size() == 1 && scanned.macros[0].contains("#define TWICE(x)"), "tree-sitter keeps macros");

        auto const find_symbol = [&](std::string_view kind, std::string_view name) -> compress::cpp::symbol const* {
            for (auto const& sym : scanned.symbols) {
                if (sym.kind == kind && sym.name == name) {
                    return &sym;
                }
            }
            return nullptr;
        };

        auto const* box = find_symbol("class", "Box");
        check(box != nullptr, "template class is extracted");
        if (box != nullptr) {
            check(box->container && box->line == 6 && box->end_line == 13, "template class range is exact");
            check(box->doc == "Box documentation.", "template class keeps its doc comment");
            check(box->signature.contains("template <typename T>") && box->signature.ends_with("class Box"),
                  "template prefix stays in the signature");
        }

        auto const* get = find_symbol("function", "get");
        check(get != nullptr, "member function is extracted");
        if (get != nullptr) {
            check(get->has_body && get->line == 10 && get->end_line == 10, "member function is elided");
            check(get->doc == "Returns the value.", "member function keeps its doc comment");
        }

        auto const* value = find_symbol("variable", "value_");
        check(value != nullptr, "brace-initialized field is a variable");
        if (value != nullptr) {
            check(!value->has_body && value->line == 12, "field range is exact");
        }

        auto const* outer = find_symbol("namespace", "outer");
        check(outer != nullptr, "outer namespace is extracted");
        if (outer != nullptr) {
            check(outer->container && outer->depth == 0 && outer->line == 15 && outer->end_line == 20,
                  "outer namespace range is exact");
        }

        auto const* inner = find_symbol("namespace", "inner");
        check(inner != nullptr, "inner namespace is extracted");
        if (inner != nullptr) {
            check(inner->container && inner->depth == 1 && inner->line == 16 && inner->end_line == 19,
                  "inner namespace range is exact");
        }

        auto const* color = find_symbol("enum", "Color");
        check(color != nullptr, "enum class is extracted");
        if (color != nullptr) {
            check(color->verbatim && color->line == 17 && color->end_line == 17, "enum range is exact");
            check(color->signature.starts_with("enum class Color") && color->signature.ends_with("};"),
                  "enum class signature is verbatim");
        }

        auto const* point = find_symbol("struct", "Point");
        check(point != nullptr, "nested struct is extracted");
        if (point != nullptr) {
            check(point->container && point->depth == 2 && point->line == 18, "nested struct depth is exact");
        }

        auto const* nested = find_symbol("namespace", "a::b");
        check(nested != nullptr, "nested namespace syntax is extracted");
        if (nested != nullptr) {
            check(nested->container && nested->depth == 0 && nested->line == 22 && nested->end_line == 29,
                  "nested namespace range is exact");
        }

        auto const* concept_symbol = find_symbol("concept", "Addable");
        check(concept_symbol != nullptr, "concept is extracted");
        if (concept_symbol != nullptr) {
            check(concept_symbol->line == 23 && concept_symbol->signature.contains("template <typename T>") &&
                    concept_symbol->signature.contains("concept Addable"),
                  "concept keeps its template signature");
        }

        auto const* alias = find_symbol("using", "Alias");
        check(alias != nullptr && alias->depth == 1, "using alias is extracted in the namespace");

        auto const* extern_block = find_symbol("extern", "");
        check(extern_block != nullptr && extern_block->container && extern_block->depth == 1,
              "extern C block is a container");

        auto const* c_func = find_symbol("function", "c_func");
        check(c_func != nullptr && c_func->depth == 2 && !c_func->has_body, "extern C prototype is extracted");

        auto const* add = find_symbol("function", "add");
        check(add != nullptr, "template function is extracted");
        if (add != nullptr) {
            check(add->has_body && add->line == 32 && add->end_line == 35, "template function range is exact");
            check(add->doc == "Adds two values.", "template function keeps its doc comment");
            check(add->signature.contains("template <typename T>") && add->signature.contains("T add(T a, T b)"),
                  "template function signature is complete");
        }

        auto const rendered = compress::cpp::render(scanned, 1);
        check_absent(rendered, "return a + b", "function bodies are elided");
        check_absent(rendered, "return value_", "member function bodies are elided");
        check_contains(rendered, "// Box documentation.", "class doc comment renders");
        check_contains(rendered, "// Returns the value.", "member doc comment renders");
        check_contains(rendered, "concept Addable", "concept renders");

        auto const level2 = compress::cpp::render(scanned, 2);
        check_absent(level2, "Box documentation", "level 2 drops doc comments");
        check_contains(level2, "#define TWICE", "level 2 keeps macros");

        auto const level3 = compress::cpp::render(scanned, 3);
        check_absent(level3, "#define TWICE", "level 3 drops macros");
    }

    void test_cpp_fallback() {
        std::string const src =
          "#include <string>\n"
          "struct Broken {\n"
          "    int x;\n";
        auto const scanned = compress::cpp::scan(src);
        check(scanned.includes.size() == 1 && scanned.includes[0] == "#include <string>", "fallback keeps includes");
        bool found = false;
        for (auto const& sym : scanned.symbols) {
            found = found || (sym.kind == "struct" && sym.name == "Broken");
        }
        check(found, "fallback scanner handles an unclosed struct");
    }

    void test_cpp_tree_sitter_declarators() {
        std::string const src =
          "typedef struct { int field; } Foo;\n"
          "typedef enum { Red, Green } Color;\n"
          "int (*fp)(int);\n"
          "int value = make(1);\n";
        auto const scanned = compress::cpp::scan(src);

        auto const find_symbol = [&](std::string_view kind, std::string_view name) -> compress::cpp::symbol const* {
            for (auto const& sym : scanned.symbols) {
                if (sym.kind == kind && sym.name == name) {
                    return &sym;
                }
            }
            return nullptr;
        };

        auto const* foo = find_symbol("typedef", "Foo");
        check(foo != nullptr && foo->signature == "typedef struct Foo", "anonymous struct typedef keeps its alias");
        auto const* color = find_symbol("typedef", "Color");
        check(color != nullptr && color->signature == "typedef enum Color", "anonymous enum typedef keeps its alias");
        auto const* fp = find_symbol("variable", "fp");
        check(fp != nullptr && fp->line == 3, "function pointer is a variable");
        auto const* value = find_symbol("variable", "value");
        check(value != nullptr && value->line == 4, "call initializer is a variable, not a function");
        check(find_symbol("function", "make") == nullptr, "call initializer does not invent a function");
    }

    // -- csv.sample -------------------------------------------------------------

    void test_csv_sample() {
        std::string csv = "date,symbol,close\n";
        for (int i = 1; i <= 20; ++i) {
            csv += std::format("1405/07/{:02},foolad,{}\n", i, 1000 + i);
        }

        compress::region r;
        r.path = "b.csv";
        r.lang = "csv";
        r.text = csv;

        auto const o = run("csv.sample", r);
        check(o.changed, "csv.sample changed");
        check(o.markdown.starts_with("date,symbol,close\n"), "csv.sample keeps the header first");
        check_contains(o.markdown, "1405/07/01,foolad,1001", "csv.sample keeps the first rows");
        check_absent(o.markdown, "1405/07/20", "csv.sample drops the tail");
        check_contains(o.legend, "csv.sample", "csv.sample legend names the unit");
        check_contains(o.legend, "3 columns", "csv.sample legend counts columns");
        check_contains(o.legend, "20 rows", "csv.sample legend counts rows");
    }

    void test_csv_small_untouched() {
        compress::region r;
        r.path = "tiny.csv";
        r.lang = "csv";
        r.text = "a,b\n1,2\n3,4\n";
        check(!run("csv.sample", r).changed, "a short csv is left alone");
    }

    void test_csv_sniffed_from_text() {
        // No path and no language: the content sniff must still claim a table.
        std::string csv;
        for (int i = 0; i < 12; ++i) {
            csv += std::format("{},{}\n", i, i * 2);
        }
        compress::region r;
        r.text = csv;
        check(run("csv.sample", r).changed, "a bare csv block is sniffed");
    }

    // -- gtest.units ------------------------------------------------------------

    void test_gtest_units() {
        std::string body;
        for (int i = 1; i <= 6; ++i) {
            body += std::format("TEST(Math, T{}) {{\n    EXPECT_EQ({} + 0, {});\n}}\n\n", i, i, i);
        }
        compress::region r;
        r.path = "t.cpp";
        r.lang = "cpp";
        r.text = body;

        auto const general = run("gtest.units", r);
        check(general.changed, "gtest.units changed in general mode");
        check_contains(general.legend, "gtest.units", "gtest.units legend names the unit");

        compress::signals fix;
        fix.mode         = signals::intent::fix;
        fix.focus        = {"Math.T3"};
        auto const fixed = run("gtest.units", r, fix);
        check(fixed.changed, "gtest.units changed in fix mode");
        check_contains(fixed.markdown, "EXPECT_EQ(3 + 0, 3)", "gtest.units keeps the failed body");
        check_absent(fixed.markdown, "EXPECT_EQ(6 + 0, 6)", "gtest.units elides the far passing bodies");
        check_contains(fixed.legend, "Only failed bodies are kept", "fix legend explains the rule");
    }

    void test_gtest_fix_without_failure_is_untouched() {
        compress::region r;
        r.path = "t.cpp";
        r.lang = "cpp";
        r.text = "TEST(Math, T1) {\n    EXPECT_TRUE(true);\n}\n\nTEST(Math, T2) {\n    EXPECT_TRUE(true);\n}\n";
        compress::signals fix;
        fix.mode = signals::intent::fix;
        check(!run("gtest.units", r, fix).changed, "fix mode without a failure keeps the whole file");
    }

    // -- the document engine ----------------------------------------------------

    std::string fenced_cpp() {
        std::string doc = "before\n\n```cpp\n";
        for (int i = 0; i < 8; ++i) {
            doc += std::format("int f{}() {{\n    return {};\n}}\n\n", i, i);
        }
        doc += "```\n\nafter\n";
        return doc;
    }

    void test_document() {
        compress::options opt;
        opt.force = true;

        std::string const doc = fenced_cpp();
        auto const        rep = compress::compress_document(doc, no_signals, opt);
        check(rep.changed, "document changed");
        check(rep.regions == 1, "one region compressed");
        check_contains(rep.text, "[compressed]", "the summary line is prepended");
        check_contains(rep.text, "before", "literal text before the fence is kept");
        check_contains(rep.text, "after", "literal text after the fence is kept");
        check_contains(rep.text, "int f0()", "signature kept");
        check_absent(rep.text, "return 0;", "body elided");
    }

    void test_document_unchanged_round_trips() {
        auto const rep = compress::compress_document("just text\n", no_signals, no_options);
        check(!rep.changed, "plain text is unchanged");
        check_eq(rep.text, "just text\n", "plain text round-trips byte-for-byte");
    }

    void test_scan_file_wrapper_path() {
        auto const path_of = [](std::span<compress::piece const> pieces) {
            for (auto const& piece : pieces) {
                if (piece.fenced) {
                    return piece.body.path;
                }
            }
            return std::string{};
        };
        auto const chat = compress::scan_markdown("### a.cpp\n\n```cpp\nint x;\n```\n");
        check(path_of(chat) == "a.cpp", "chat header names the region path");

        auto const api = compress::scan_markdown("<file name=\"a.cpp\">\n```cpp\nint x;\n```\n</file>\n\n");
        check(path_of(api) == "a.cpp", "api <file> wrapper names the region path");
    }

    void test_focal_region_is_untouched() {
        compress::options opt;
        opt.force = true;
        compress::signals focused;
        focused.focus = {"a.cpp"};

        std::string const doc = "### a.cpp\n\n```cpp\nint f() {\n    return 1;\n}\n```\n";
        auto const        rep = compress::compress_document(doc, focused, opt);
        check(!rep.changed, "a focal region is never compressed");

        auto const lines = compress::explain(doc, focused, opt);
        check(lines.size() == 1 && lines[0].contains("keep (focal)"), "explain reports the focal region");
    }

    void test_budget_raises_the_level() {
        std::string const doc = fenced_cpp();
        compress::options loose;
        loose.force             = true;
        compress::options tight = loose;
        tight.budget_lines      = 1;
        auto const a            = compress::compress_document(doc, no_signals, loose);
        auto const b            = compress::compress_document(doc, no_signals, tight);
        check(a.changed && b.changed, "both budgeted renders changed");
        check(b.after <= a.after, "a tight budget never grows the output");
    }

    void test_only_and_skip() {
        compress::options skip;
        skip.force            = true;
        skip.skip             = {"cpp.symbols"};
        std::string const doc = fenced_cpp();
        check(!compress::compress_document(doc, no_signals, skip).changed, "--skip disables the unit");

        compress::options only;
        only.force = true;
        only.only  = {"csv.sample"};
        check(!compress::compress_document(doc, no_signals, only).changed, "--only restricts to the unit");
    }

    void test_catalog() {
        check(compress::find_compressor("cpp.symbols") != nullptr, "cpp.symbols registered");
        check(compress::find_compressor("csv.sample") != nullptr, "csv.sample registered");
        check(compress::find_compressor("gtest.units") != nullptr, "gtest.units registered");
        check(compress::find_compressor("include.map") != nullptr, "include.map registered");
        check(compress::find_compressor("no.such.unit") == nullptr, "unknown unit is not found");
        check(compress::get_all_compressors().size() >= 4, "the catalog lists the units");
    }

} // namespace

int main() {
    try {
        test_signals();
        test_cpp_symbols();
        test_cpp_render();
        test_cpp_tree_sitter_features();
        test_cpp_fallback();
        test_cpp_tree_sitter_declarators();
        test_csv_sample();
        test_csv_small_untouched();
        test_csv_sniffed_from_text();
        test_gtest_units();
        test_gtest_fix_without_failure_is_untouched();
        test_document();
        test_document_unchanged_round_trips();
        test_scan_file_wrapper_path();
        test_focal_region_is_untouched();
        test_budget_raises_the_level();
        test_only_and_skip();
        test_catalog();
    } catch (std::exception const& error) {
        std::println(stderr, "FAIL: unexpected exception: {}", error.what());
        return 1;
    }

    if (failures == 0) {
        std::println("all compress tests passed");
        return 0;
    }
    std::println(stderr, "{} compress test(s) failed", failures);
    return 1;
}
