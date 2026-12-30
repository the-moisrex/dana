// Offline code-intelligence fallback: outline, workspace symbols, definitions,
// references, hover and tree-sitter diagnostics.
#include "../../toolkit/code_intel.hpp"
#include "../../toolkit/symbol_index.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <print>
#include <string>
#include <string_view>
#include <system_error>
#include <unistd.h>
#include <vector>

namespace toolkit = dana::toolkit;
namespace syntax  = dana::syntax;

namespace {

    constexpr std::size_t kHelperColumn        = 5;
    constexpr std::size_t kMainLine            = 5;
    constexpr std::size_t kReferenceLine       = 6;
    constexpr std::size_t kReferenceColumn     = 12;
    constexpr std::size_t kIdentifierOffset    = 5;
    constexpr std::size_t kNonIdentifierOffset = 4;

    struct checker {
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

    void write_file(std::filesystem::path const& path, std::string_view text) {
        std::filesystem::create_directories(path.parent_path());
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        out << text;
    }

    class temp_tree {
      public:
        explicit temp_tree(std::string_view name)
          : root_(std::filesystem::temp_directory_path() / (std::string(name) + "-" + std::to_string(::getpid()))) {
            std::error_code error_code;
            std::filesystem::remove_all(root_, error_code);
            std::filesystem::create_directories(root_);
        }

        temp_tree(temp_tree const&)            = delete;
        temp_tree& operator=(temp_tree const&) = delete;
        temp_tree(temp_tree&&)                 = delete;
        temp_tree& operator=(temp_tree&&)      = delete;

        ~temp_tree() {
            std::error_code error_code;
            std::filesystem::remove_all(root_, error_code);
        }

        [[nodiscard]] std::filesystem::path const& path() const noexcept {
            return root_;
        }

      private:
        std::filesystem::path root_;
    };

    class cache_scope {
      public:
        explicit cache_scope(std::filesystem::path const& dir) {
            // NOLINTNEXTLINE(concurrency-mt-unsafe)
            if (char const* previous = std::getenv("PROMPT_SYMBOL_CACHE_DIR"); previous != nullptr) {
                saved_ = previous;
                had_   = true;
            }
            ::setenv("PROMPT_SYMBOL_CACHE_DIR", dir.c_str(), 1); // NOLINT(concurrency-mt-unsafe)
            toolkit::reset_symbol_index();
        }

        cache_scope(cache_scope const&)            = delete;
        cache_scope& operator=(cache_scope const&) = delete;
        cache_scope(cache_scope&&)                 = delete;
        cache_scope& operator=(cache_scope&&)      = delete;

        ~cache_scope() {
            if (had_) {
                ::setenv("PROMPT_SYMBOL_CACHE_DIR", saved_.c_str(), 1); // NOLINT(concurrency-mt-unsafe)
            } else {
                ::unsetenv("PROMPT_SYMBOL_CACHE_DIR");                  // NOLINT(concurrency-mt-unsafe)
            }
            toolkit::reset_symbol_index();
        }

      private:
        std::string saved_;
        bool        had_ = false;
    };

    void test_outline_and_symbols(checker& check, temp_tree const& tree) {
        cache_scope const cache(tree.path() / "cache");
        write_file(
          tree.path() / "main.cpp",
          "int helper() {\n"
          "    return 1;\n"
          "}\n"
          "\n"
          "int main() {\n"
          "    return helper();\n"
          "}\n");
        write_file(tree.path() / "script.py",
                   "def greet(name):\n"
                   "    return name\n"
                   "\n"
                   "def main():\n"
                   "    return greet(\"x\")\n");

        auto const outline = toolkit::document_outline(tree.path() / "main.cpp");
        check.expect(outline.size() == 2, "outline has one entry per declaration");
        check.expect(
          std::ranges::any_of(outline,
                              [](toolkit::code_symbol const& symbol) {
                                  return symbol.name == "helper" && symbol.line == 1 &&
                                         symbol.column == kHelperColumn && symbol.kind == syntax::symbol_kind::function;
                              }),
          "cpp outline records helper with position and kind");
        check.expect(std::ranges::any_of(outline,
                                         [](toolkit::code_symbol const& symbol) {
                                             return symbol.name == "main" && symbol.line == kMainLine &&
                                                    symbol.column == kHelperColumn;
                                         }),
                     "cpp outline records main");

        auto const python = toolkit::document_outline(tree.path() / "script.py");
        check.expect(python.size() == 2, "python outline has both functions");
        check.expect(
          std::ranges::any_of(python,
                              [](toolkit::code_symbol const& symbol) {
                                  return symbol.name == "greet" && symbol.line == 1 && symbol.column == kHelperColumn;
                              }),
          "python outline records greet");

        auto const found = toolkit::workspace_symbols(tree.path(), "help");
        check.expect(found.size() == 1 && found.front().name == "helper", "workspace symbols filter by query");

        auto const limited = toolkit::workspace_symbols(tree.path(), "", 2);
        check.expect(limited.size() == 2, "workspace symbols honor the limit");
    }

    void test_definitions_references_hover(checker& check, temp_tree const& tree) {
        cache_scope const cache(tree.path() / "cache");
        write_file(
          tree.path() / "main.cpp",
          "int helper() {\n"
          "    return 1;\n"
          "}\n"
          "\n"
          "int main() {\n"
          "    return helper();\n"
          "}\n");
        write_file(tree.path() / "other.cpp",
                   "int helper();\n"
                   "int use() { return helper(); }\n");

        auto const definitions = toolkit::definitions("helper", tree.path());
        check.expect(definitions.size() == 2, "definitions return declaration and definition");
        check.expect(std::ranges::any_of(definitions,
                                         [&](toolkit::code_location const& location) {
                                             return location.path == tree.path() / "main.cpp" && location.line == 1 &&
                                                    location.column == kHelperColumn;
                                         }),
                     "definition location has line and column");

        check.expect(toolkit::identifier_at("int helper()", kIdentifierOffset) == "helper",
                     "identifier_at finds the token");
        check.expect(toolkit::identifier_at("int ()", kNonIdentifierOffset).empty(),
                     "identifier_at rejects non-identifiers");

        auto const refs = toolkit::references("helper", tree.path(), false);
        check.expect(refs.size() == 2, "references exclude declarations by default");
        check.expect(
          std::ranges::any_of(refs,
                              [&](toolkit::code_location const& location) {
                                  return location.path == tree.path() / "main.cpp" && location.line == kReferenceLine &&
                                         location.column == kReferenceColumn;
                              }),
          "reference location is exact");
        auto const with_decl = toolkit::references("helper", tree.path(), true);
        check.expect(with_decl.size() == 4, "references include declarations when requested");

        auto const content = [&] {
            std::ifstream input(tree.path() / "main.cpp", std::ios::binary);
            return std::string(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
        }();
        auto const offset = content.find("helper", content.find("return"));
        auto const hover  = toolkit::hover_at(tree.path() / "main.cpp", offset, tree.path());
        check.expect(hover.has_value(), "hover finds the enclosing function");
        if (hover.has_value()) {
            check.expect(hover->name == "helper", "hover returns the enclosing symbol name");
            check.expect(hover->signature.contains("int helper()"), "hover returns the signature");
        }

        auto const named = toolkit::hover_symbol("helper", tree.path());
        check.expect(named.has_value() && named->signature.contains("int helper()"), "hover_symbol resolves by name");
    }

    void test_diagnostics(checker& check, temp_tree const& tree) {
        cache_scope const cache(tree.path() / "cache");
        write_file(tree.path() / "broken.py", "def broken(:\n    pass\n");
        auto const diagnostics = toolkit::syntax_diagnostics(tree.path() / "broken.py");
        check.expect(!diagnostics.empty(), "broken python produces syntax diagnostics");
        if (!diagnostics.empty()) {
            check.expect(diagnostics.front().source == "tree-sitter", "diagnostic source is tree-sitter");
            check.expect(diagnostics.front().severity == "error", "diagnostic severity is error");
            check.expect(diagnostics.front().line >= 1, "diagnostic line is 1-based");
        }

        std::string const valid      = "def ok():\n    return 1\n";
        std::string const invalid    = "def ok(:\n    return 1\n";
        auto const        introduced = toolkit::introduced_syntax_errors("sample.py", valid, invalid);
        check.expect(!introduced.empty(), "a clean-to-broken edit introduces syntax errors");
        check.expect(toolkit::introduced_syntax_errors("sample.py", invalid, invalid).empty(),
                     "an edit that adds no errors is allowed");
        check.expect(toolkit::introduced_syntax_errors("sample.txt", valid, invalid).empty(),
                     "an unsupported language is ignored");
        auto const formatted = toolkit::format_syntax_diagnostics(introduced);
        check.expect(formatted.contains("sample.py:1:"), "formatted diagnostics include path and position");
    }

} // namespace

int main() {
    try {
        checker         check;
        temp_tree const tree("dana-code-intel");
        test_outline_and_symbols(check, tree);
        test_definitions_references_hover(check, tree);
        test_diagnostics(check, tree);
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
