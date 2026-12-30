#include "../../syntax/parser.hpp"
#include "../../syntax/symbols.hpp"

#include <cstdio>
#include <exception>
#include <print>
#include <string>
#include <string_view>
#include <type_traits>

namespace syntax = dana::syntax;

static_assert(std::is_trivially_copyable_v<syntax::query_capture>);
static_assert(std::is_trivially_copyable_v<syntax::symbol>);
static_assert(std::is_trivially_copyable_v<syntax::syntax_error>);

namespace {

    class checker {
      public:
        void expect(bool condition, char const* what) {
            if (!condition) {
                std::println(stderr, "FAIL: {}", what);
                ++failures_;
            }
        }

        [[nodiscard]] int failures() const noexcept {
            return failures_;
        }

      private:
        int failures_ = 0;
    };

    bool has_symbol(syntax::document const& doc,
                    std::string_view        name,
                    syntax::symbol_kind     kind,
                    std::string_view        signature_part) {
        bool found = false;
        syntax::for_each_symbol(doc, [&](syntax::symbol const& item) {
            if (
              item.name(doc.text()) == name && item.kind == kind && item.signature(doc.text()).contains(signature_part))
            {
                found = true;
            }
        });
        return found;
    }

    void test_language_ids(checker& check) {
        check.expect(syntax::language_id_for_name("cpp") == syntax::language_id::cpp, "cpp resolves to an id");
        check.expect(syntax::language_id_for_name("c++") == syntax::language_id::cpp, "aliases resolve to an id");
        check.expect(syntax::language_id_for_name("nope") == syntax::language_id::none, "unknown names are none");
        check.expect(syntax::language_name(syntax::language_id::python) == "python", "ids resolve back to names");
        check.expect(syntax::language_name(syntax::language_id::none).empty(), "none has no name");
        check.expect(syntax::language_id_for_path("src/main.cpp") == syntax::language_id::cpp,
                     "cpp paths resolve without allocating");
        check.expect(syntax::language_id_for_path("script.py") == syntax::language_id::python, "python paths resolve");
        check.expect(syntax::language_id_for_path("noext") == syntax::language_id::none, "unknown paths are none");
        check.expect(syntax::symbol_kind_name(syntax::symbol_kind::concept_) == "concept",
                     "concept has a stable kind name");
        check.expect(syntax::symbol_kind_from_name("struct") == syntax::symbol_kind::struct_, "kind names round-trip");
    }

    void test_rich_captures(checker& check) {
        constexpr std::string_view source     = "int answer = 42;";
        constexpr std::string_view name_text  = "answer";
        auto const                 name_begin = source.find(name_text);
        auto const                 name_end   = name_begin + name_text.size();
        auto const                 decl_end   = source.find(';');
        auto const                 doc        = syntax::document::parse("cpp", source);
        check.expect(doc.has_value(), "cpp parses");
        if (!doc.has_value()) {
            return;
        }
        check.expect(!doc->has_error(), "valid cpp has no syntax errors");
        auto const compiled = doc->compile_query("(init_declarator declarator: (identifier) @name)");
        check.expect(compiled.has_value(), "query compiles");
        if (!compiled.has_value()) {
            return;
        }
        auto const name_id = doc->type_id("identifier");
        auto const decl_id = doc->type_id("init_declarator");
        auto const field   = doc->field_id("declarator");
        check.expect(name_id.has_value(), "node type name resolves to an id");
        check.expect(decl_id.has_value(), "parent type name resolves to an id");
        check.expect(field.has_value(), "field name resolves to an id");
        check.expect(compiled->capture_id("name") == 0, "capture name resolves to an id");
        check.expect(compiled->capture_name(0) == "name", "capture id resolves to a name");

        bool seen = false;
        doc->for_each_capture(*compiled, [&](syntax::query_capture const& capture) {
            seen = true;
            check.expect(compiled->capture_name(capture.capture_id) == "name", "capture id is reported");
            check.expect(capture.node_type == name_id.value(), "capture carries the node type id");
            check.expect(capture.parent_type == decl_id.value(), "capture carries the parent type id");
            check.expect(capture.field_id == field.value(), "capture carries the field id");
            check.expect(doc->field_name(capture.field_id) == "declarator", "field id resolves to a name");
            check.expect(capture.has(syntax::capture_flag::named), "named flag is set");
            check.expect(capture.has(syntax::capture_flag::has_field), "has_field flag is set");
            check.expect(capture.begin == name_begin && capture.end == name_end, "capture byte range is exact");
            check.expect(capture.start.row == 0 && capture.start.column == name_begin, "capture start point is exact");
            check.expect(capture.parent_begin == name_begin && capture.parent_end == decl_end,
                         "parent range is reported");
        });
        check.expect(seen, "query yields a capture");

        auto const* const highlights = doc->bundled_query(syntax::query_kind::highlights);
        check.expect(highlights != nullptr && highlights->valid(), "bundled highlights query is available");
        check.expect(doc->bundled_query(syntax::query_kind::highlights) == highlights, "bundled query is cached");

        auto const json = syntax::document::parse("json", "{}");
        check.expect(json.has_value(), "json parses");
        if (json.has_value()) {
            check.expect(json->bundled_query(syntax::query_kind::tags) == nullptr,
                         "languages without tags have no tags query");
        }
    }

    void test_errors_and_updates(checker& check) {
        auto const broken = syntax::document::parse("cpp", "int main( {");
        check.expect(broken.has_value(), "broken source still parses");
        if (broken.has_value()) {
            check.expect(broken->has_error(), "syntax errors are reported");
        }

        auto const first = syntax::document::parse_owned("cpp", "int value = 1;");
        check.expect(first.has_value(), "owned document parses");
        if (!first.has_value()) {
            return;
        }
        check.expect(first->text() == "int value = 1;", "owned document keeps its text");
        auto const updated = first->update_owned("int value = 2;\nint other = 3;");
        check.expect(updated.has_value(), "incremental update parses");
        if (updated.has_value()) {
            check.expect(updated->text() == "int value = 2;\nint other = 3;", "updated document has the new text");
            check.expect(!updated->has_error(), "updated document is valid");
            auto const compiled = updated->compile_query("(number_literal) @number");
            check.expect(compiled.has_value(), "updated document compiles queries");
            if (compiled.has_value()) {
                int count = 0;
                updated->for_each_capture(*compiled, [&](syntax::query_capture const&) {
                    ++count;
                });
                check.expect(count == 2, "updated document queries the new tree");
            }
        }
    }

    void test_symbols(checker& check) {
        auto const cpp_doc = syntax::document::parse(
          "cpp",
          "int add(int a, int b) {\n"
          "    return a + b;\n"
          "}\n"
          "\n"
          "class Widget {\n"
          "public:\n"
          "    int value() const { return 42; }\n"
          "};\n");
        check.expect(cpp_doc.has_value(), "cpp symbol source parses");
        if (cpp_doc.has_value()) {
            check.expect(has_symbol(*cpp_doc, "add", syntax::symbol_kind::function, "int add(int a, int b)"),
                         "cpp functions are extracted with signatures");
            check.expect(has_symbol(*cpp_doc, "Widget", syntax::symbol_kind::class_, "class Widget"),
                         "cpp classes are extracted");
            bool line_ok = false;
            syntax::for_each_symbol(*cpp_doc, [&](syntax::symbol const& item) {
                if (item.name(cpp_doc->text()) == "add") {
                    line_ok = item.start_line == 1 && item.end_line == 3;
                }
            });
            check.expect(line_ok, "cpp function line range includes its body");
        }

        auto const c_doc =
          syntax::document::parse("c", "struct Point { int x; };\nint square(int x) { return x * x; }\n");
        check.expect(c_doc.has_value(), "c symbol source parses");
        if (c_doc.has_value()) {
            check.expect(has_symbol(*c_doc, "Point", syntax::symbol_kind::struct_, "struct Point"),
                         "c structs are extracted");
            check.expect(has_symbol(*c_doc, "square", syntax::symbol_kind::function, "int square(int x)"),
                         "c functions are extracted");
        }

        auto const python_doc = syntax::document::parse(
          "python",
          "def greet(name):\n"
          "    return name\n"
          "\n"
          "class Greeter:\n"
          "    pass\n");
        check.expect(python_doc.has_value(), "python symbol source parses");
        if (python_doc.has_value()) {
            check.expect(has_symbol(*python_doc, "greet", syntax::symbol_kind::function, "def greet(name):"),
                         "python functions are extracted");
            check.expect(has_symbol(*python_doc, "Greeter", syntax::symbol_kind::class_, "class Greeter"),
                         "python classes are extracted");
        }

        auto const js_doc = syntax::document::parse(
          "javascript",
          "function hello() {\n"
          "  return 1;\n"
          "}\n"
          "class Box {}\n");
        check.expect(js_doc.has_value(), "javascript symbol source parses");
        if (js_doc.has_value()) {
            check.expect(has_symbol(*js_doc, "hello", syntax::symbol_kind::function, "function hello()"),
                         "javascript functions are extracted");
            check.expect(has_symbol(*js_doc, "Box", syntax::symbol_kind::class_, "class Box"),
                         "javascript classes are extracted");
        }

        auto const rust_doc = syntax::document::parse(
          "rust",
          "fn add(a: i32, b: i32) -> i32 { a + b }\n"
          "struct Point { x: i32 }\n");
        check.expect(rust_doc.has_value(), "rust symbol source parses");
        if (rust_doc.has_value()) {
            check.expect(has_symbol(*rust_doc, "add", syntax::symbol_kind::function, "fn add"),
                         "rust functions are extracted");
            check.expect(has_symbol(*rust_doc, "Point", syntax::symbol_kind::struct_, "struct Point"),
                         "rust structs are extracted");
        }

        auto const go_doc = syntax::document::parse(
          "go",
          "package main\n"
          "func add(a int, b int) int { return a + b }\n"
          "type Point struct { X int }\n");
        check.expect(go_doc.has_value(), "go symbol source parses");
        if (go_doc.has_value()) {
            check.expect(has_symbol(*go_doc, "add", syntax::symbol_kind::function, "func add"),
                         "go functions are extracted");
            check.expect(has_symbol(*go_doc, "Point", syntax::symbol_kind::type, "type Point"),
                         "go types are extracted");
        }
    }

    void test_error_nodes(checker& check) {
        auto const valid = syntax::document::parse("cpp", "int main() { return 0; }");
        check.expect(valid.has_value(), "valid source parses for error traversal");
        if (valid.has_value()) {
            int errors = 0;
            valid->for_each_error([&](syntax::syntax_error const&) {
                ++errors;
            });
            check.expect(errors == 0, "valid source has no syntax error nodes");
        }

        auto const broken = syntax::document::parse("cpp", "int main( {");
        check.expect(broken.has_value(), "broken source parses for error traversal");
        if (broken.has_value()) {
            int errors = 0;
            broken->for_each_error([&](syntax::syntax_error const& error) {
                ++errors;
                check.expect(error.start.row <= error.end_point.row, "error range is ordered");
            });
            check.expect(errors > 0, "broken source yields error nodes");
        }

        auto const missing = syntax::document::parse("cpp", "int main() { return 0 }");
        check.expect(missing.has_value(), "source with a missing token parses");
        if (missing.has_value()) {
            bool found_missing = false;
            missing->for_each_error([&](syntax::syntax_error const& error) {
                found_missing = found_missing || error.missing;
            });
            check.expect(found_missing, "missing tokens are reported");
        }
    }

} // namespace

int main() {
    try {
        checker check;
        test_language_ids(check);
        test_rich_captures(check);
        test_errors_and_updates(check);
        test_error_nodes(check);
        test_symbols(check);
        if (check.failures() != 0) {
            std::println(stderr, "{} failure(s)", check.failures());
            return 1;
        }
        return 0;
    } catch (std::exception const& error) {
        static_cast<void>(std::fputs("unexpected exception: ", stderr));
        static_cast<void>(std::fputs(error.what(), stderr));
        static_cast<void>(std::fputc('\n', stderr));
        return 1;
    } catch (...) {
        static_cast<void>(std::fputs("unexpected exception\n", stderr));
        return 1;
    }
}
