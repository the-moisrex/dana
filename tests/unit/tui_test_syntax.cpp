#include "../../syntax/highlight.hpp"
#include "../../syntax/language.hpp"
#include "../../syntax/parser.hpp"
#include "../../tui/app/render/output.hpp"
#include "../../tui/markdown/markdown.hpp"
#include "../../tui/ui/syntax_theme.hpp"
#include "../../tui/ui/theme.hpp"

#include <algorithm>
#include <cstdio>
#include <exception>
#include <print>
#include <string>
#include <string_view>
#include <vector>

namespace syntax = dana::syntax;
namespace tui    = dana::tui;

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

    bool has_kind(std::vector<syntax::highlight_span> const& spans, syntax::token_kind kind) {
        return std::ranges::any_of(spans, [kind](syntax::highlight_span const& span) {
            return span.kind == kind;
        });
    }

    std::string plain_text(std::vector<tui::styled_line> const& lines) {
        std::string out;
        for (auto const& line : lines) {
            for (auto const& span : line.spans) {
                out += span.text;
            }
            out += '\n';
        }
        return out;
    }

    bool any_span_fg(std::vector<tui::styled_line> const& lines, tui::color const& foreground) {
        for (auto const& line : lines) {
            for (auto const& span : line.spans) {
                if (span.st.fg == foreground) {
                    return true;
                }
            }
        }
        return false;
    }

    bool any_span_bg(std::vector<tui::styled_line> const& lines, tui::color const& background) {
        for (auto const& line : lines) {
            for (auto const& span : line.spans) {
                if (span.st.bg == background) {
                    return true;
                }
            }
        }
        return false;
    }

    void test_language_detection(checker& check) {
        check.expect(syntax::language_for_fence("cpp") == "cpp", "fence info resolves cpp");
        check.expect(syntax::language_for_fence("{.python}") == "python", "braced fence info resolves python");
        check.expect(syntax::language_for_fence("language-c++") == "cpp", "language- prefix resolves cpp");
        check.expect(syntax::language_for_fence("text").empty(), "plain text fences are not highlighted");
        check.expect(syntax::language_for_path("src/main.cpp") == "cpp", "cpp extension resolves");
        check.expect(syntax::language_for_path("/tmp/script.py") == "python", "python extension resolves");
        check.expect(syntax::language_for_path(".bashrc") == "bash", "dotfile shell config resolves");
        check.expect(syntax::language_for_content("#!/usr/bin/env python3\nprint(1)\n") == "python",
                     "python shebang resolves");
        check.expect(syntax::language_for_content("diff --git a/x b/x\n--- a/x\n+++ b/x\n") == "diff",
                     "diff header resolves");
    }

    void test_highlight_spans(checker& check) {
        auto const cpp = syntax::highlight("cpp", "int main() { return 42; }");
        check.expect(has_kind(cpp, syntax::token_kind::keyword), "cpp keywords are highlighted");
        check.expect(has_kind(cpp, syntax::token_kind::number), "cpp numbers are highlighted");

        constexpr std::string_view multiline_source = "/* first\nsecond */\nint value = 1;\n";
        auto const                 multiline        = syntax::highlight("cpp", multiline_source);
        bool                       covers_second    = false;
        for (auto const& span : multiline) {
            if (span.kind == syntax::token_kind::comment && span.begin == 0 &&
                span.end >= std::string_view("/* first\nsecond */").size())
            {
                covers_second = true;
            }
        }
        check.expect(covers_second, "multi-line comments stay one highlight span");

        auto const python = syntax::highlight("python", "def greet(name):\n    return f\"hi {name}\"\n");
        check.expect(has_kind(python, syntax::token_kind::keyword), "python keywords are highlighted");
        check.expect(has_kind(python, syntax::token_kind::string), "python strings are highlighted");
        check.expect(!has_kind(syntax::highlight("unknown", "int x = 1;"), syntax::token_kind::keyword),
                     "unknown languages fall back to plain");

        auto const doc = syntax::document::parse("cpp", "int answer = 42;");
        check.expect(doc.has_value(), "the shared document wrapper parses cpp");
        if (doc.has_value()) {
            auto const compiled = doc->compile_query("(number_literal) @number");
            check.expect(compiled.has_value(), "document compiles queries");
            if (compiled.has_value()) {
                bool found = false;
                doc->for_each_capture(*compiled, [&](syntax::query_capture const& capture) {
                    if (compiled->capture_name(capture.capture_id) == "number") {
                        found = true;
                    }
                });
                check.expect(found, "document queries return captures");
            }
        }
    }

    void test_markdown_code_highlighting(checker& check) {
        auto const theme_value = tui::make_theme("midnight");
        auto const md_theme    = tui::make_markdown_theme(theme_value, theme_value.base());

        auto const code = tui::render_markdown("```cpp\nint main() { return 42; }\n```", 60, md_theme);
        check.expect(plain_text(code).contains("int main() { return 42; }"), "highlighting preserves the code text");
        check.expect(any_span_fg(code, theme_value.syn_keyword), "fenced cpp gets keyword coloring");
        check.expect(any_span_fg(code, theme_value.syn_number), "fenced cpp gets number coloring");
        check.expect(any_span_bg(code, theme_value.code_bg), "syntax spans keep the code background");

        auto const plain = tui::render_markdown("```text\nplain words\n```", 60, md_theme);
        check.expect(!any_span_fg(plain, theme_value.syn_keyword), "text fences stay unhighlighted");
        check.expect(any_span_fg(plain, theme_value.code_fg), "unhighlighted code keeps the code foreground");
    }

    void test_preformatted_highlighting(checker& check) {
        auto const theme_value = tui::make_theme("midnight");
        auto const md_theme    = tui::make_markdown_theme(theme_value, theme_value.base());
        auto const diff        = tui::render_preformatted("--- a/x\n+++ b/x\n", 60, md_theme);
        check.expect(any_span_fg(diff, theme_value.syn_removed), "preformatted diffs highlight removed lines");
        check.expect(any_span_fg(diff, theme_value.syn_added), "preformatted diffs highlight added lines");
    }

    void test_numbered_listing_highlighting(checker& check) {
        auto const theme_value = tui::make_theme("midnight");
        auto const md_theme    = tui::make_markdown_theme(theme_value, theme_value.base());
        auto const out         = tui::detail::render_output(
          "Read file sample.py, lines 1-2\n1: def greet():\n2:     return 1\n",
          60,
          md_theme,
          theme_value,
          /*expanded=*/true,
          /*plain=*/false,
          /*folded=*/false);
        check.expect(plain_text(out.lines).contains("def greet():"), "numbered listing keeps its text");
        check.expect(any_span_fg(out.lines, theme_value.syn_keyword),
                     "numbered listing infers the language from its header");
    }

    void test_theme_roles(checker& check) {
        for (auto const& entry : tui::all_themes()) {
            check.expect(entry.value.syn_keyword != tui::color::def() || entry.name == "terminal",
                         "built-in themes define syntax colors");
        }
        auto const theme_value = tui::make_theme("midnight");
        check.expect(theme_value.syn_keyword != theme_value.fg, "syntax keyword differs from the base foreground");
    }

} // namespace

int main() {
    try {
        checker check;
        test_language_detection(check);
        test_highlight_spans(check);
        test_markdown_code_highlighting(check);
        test_preformatted_highlighting(check);
        test_numbered_listing_highlighting(check);
        test_theme_roles(check);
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
