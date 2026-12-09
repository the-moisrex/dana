#include "../../tui/markdown/markdown.hpp"
#include "../../tui/screen/screen.hpp"
#include "../../tui/text.hpp"
#include "../../tui/ui/theme.hpp"

#include <clocale>
#include <print>
#include <string>

using namespace dana::tui;

namespace {

    int failures = 0;

    void check(bool condition, char const* what) {
        if (!condition) {
            std::println(stderr, "FAIL: {}", what);
            ++failures;
        }
    }

    void test_put_and_text() {
        screen frame(10, 3);
        frame.clear();
        frame.text(0, 0, "hello", style{});
        check(frame.to_text().starts_with("hello     \n"), "text is written at the origin");
        check(frame.at(0, 0).ch == U'h', "first cell is h");
    }

    void test_wide_glyph() {
        screen frame(6, 1);
        frame.clear();
        frame.put(0, 0, U'世', style{});
        check(frame.at(0, 0).ch == U'世', "wide glyph in the first cell");
        check(frame.at(1, 0).cont, "second cell is a continuation");
        check(visible_width("世界") == 4, "two wide glyphs are four columns");
    }

    void test_fill_and_lines() {
        screen frame(5, 3);
        frame.clear();
        frame.fill(rect{0, 0, 5, 3}, U'.', style{});
        frame.hline(0, 1, 5, U'-', style{});
        check(frame.to_text() == ".....\n-----\n.....\n", "fill and hline");
    }

    void test_utf8_roundtrip() {
        check(encode_utf8(U'a') == "a", "ascii encode");
        check(encode_utf8(U'é') == "\xC3\xA9", "two-byte encode");
        auto const decoded = decode_utf8("héllo");
        check(decoded.size() == 5 && decoded[1] == U'é', "decode roundtrip");
    }

    void test_wrap() {
        auto const wrapped = wrap_lines({line_of("hello world", style{})}, 5);
        check(wrapped.size() == 2, "wraps into two lines");
        check(wrapped.size() == 2 && wrapped[0].width() == 5, "first line is five columns");
        check(wrapped.size() == 2 && wrapped[1].width() == 5, "second line is five columns");
    }

    void test_markdown() {
        auto const th    = make_theme();
        auto const md    = make_markdown_theme(th, th.base());
        auto const lines = render_markdown("# Title\n\n`code` and **bold**", 40, md);
        check(!lines.empty(), "markdown produced lines");
        bool saw_bold = false;
        bool saw_code = false;
        for (auto const& line : lines) {
            for (auto const& span : line.spans) {
                if ((span.st.attrs & attr_bold) != 0) {
                    saw_bold = true;
                }
                if (span.st.fg == th.code_fg) {
                    saw_code = true;
                }
            }
        }
        check(saw_bold, "markdown keeps bold styling");
        check(saw_code, "markdown colours inline code");
    }

    std::string plain_text(std::vector<styled_line> const& lines) {
        std::string out;
        for (auto const& line : lines) {
            for (auto const& span : line.spans) {
                out += span.text;
            }
            out += '\n';
        }
        return out;
    }

    bool any_span(std::vector<styled_line> const& lines, color const& fg) {
        for (auto const& line : lines) {
            for (auto const& span : line.spans) {
                if (span.st.fg == fg) {
                    return true;
                }
            }
        }
        return false;
    }

    void test_markdown_blocks() {
        auto const th = make_theme();
        auto const md = make_markdown_theme(th, th.base());

        auto const lists     = render_markdown("- one\n- two\n1. three\n- [x] done", 40, md);
        auto const list_text = plain_text(lists);
        check(list_text.find("• one") != std::string::npos, "unordered list gets a bullet");
        check(list_text.find("1. three") != std::string::npos, "ordered list keeps its number");
        check(list_text.find("☑ done") != std::string::npos, "task list gets a checkbox");
        check(any_span(lists, th.accent), "list markers are accent coloured");

        auto const code      = render_markdown("```cpp\nint main() {}\n```", 40, md);
        auto const code_text = plain_text(code);
        check(code_text.find("cpp") != std::string::npos, "fence shows the language");
        check(code_text.find("int main() {}") != std::string::npos, "code line is preserved");
        check(any_span(code, th.code_fg), "code block uses the code colour");

        auto const quote      = render_markdown("> quoted **text**", 40, md);
        auto const quote_text = plain_text(quote);
        check(quote_text.find("│ quoted") != std::string::npos, "blockquote gets a bar");
        check(any_span(quote, th.quote), "blockquote uses the quote colour");

        auto const link      = render_markdown("see [docs](https://example.com)", 40, md);
        auto const link_text = plain_text(link);
        check(link_text.find("docs") != std::string::npos, "link label is rendered");
        check(link_text.find("https://example.com") != std::string::npos, "link target is shown");
        check(any_span(link, th.link), "link uses the link colour");

        auto const rule = render_markdown("---", 20, md);
        check(plain_text(rule).find("─") != std::string::npos, "horizontal rule is drawn");

        auto const table      = render_markdown("| a | b |\n| --- | ---: |\n| 1 | 2 |", 40, md);
        auto const table_text = plain_text(table);
        check(table_text.find("┌") != std::string::npos, "table gets a top border");
        check(table_text.find("a") != std::string::npos && table_text.find("2") != std::string::npos,
              "table keeps header and body cells");

        auto const inline_only = render_inline("- **x** and `y`", 40, md, th.base());
        auto const inline_text = plain_text(inline_only);
        check(inline_text.find("- ") != std::string::npos, "inline renderer leaves block markers literal");
        check(inline_text.find("**") == std::string::npos, "inline renderer consumes emphasis markers");
        check(any_span(inline_only, th.code_fg), "inline renderer colours code");

        auto const bold_mid = render_markdown("**test**ing", 40, md);
        check(plain_text(bold_mid).find("**") == std::string::npos, "bold markers inside a word are consumed");
    }

} // namespace

int main() {
    (void) std::setlocale(LC_ALL, "");
    test_put_and_text();
    test_wide_glyph();
    test_fill_and_lines();
    test_utf8_roundtrip();
    test_wrap();
    test_markdown();
    test_markdown_blocks();
    return failures == 0 ? 0 : 1;
}
