#include "../../tui/markdown/markdown.hpp"
#include "../../tui/screen/screen.hpp"
#include "../../tui/text.hpp"
#include "../../tui/ui/theme.hpp"

#include <cerrno>
#include <clocale>
#include <cstring>
#include <fcntl.h>
#include <print>
#include <string>
#include <thread>
#include <unistd.h>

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
        frame.fill(rect{.x = 0, .y = 0, .w = 5, .h = 3}, U'.', style{});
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

    void test_renderer_writes_bottom_right() {
        int fds[2] = {-1, -1};
        check(::pipe2(fds, O_CLOEXEC) == 0, "pipe for renderer output");
        if (fds[0] < 0) {
            return;
        }

        screen frame(10, 3);
        frame.clear();
        frame.put(0, 0, U'A', style{});
        frame.put(9, 2, U'Z', style{});

        renderer r(color_mode::ansi16);
        r.flush(fds[1], frame, false, 0, 0);
        ::close(fds[1]);

        std::string out;
        char        buffer[4096];
        ssize_t     count = 0;
        while ((count = ::read(fds[0], buffer, sizeof(buffer))) > 0) {
            out.append(buffer, static_cast<std::size_t>(count));
        }
        ::close(fds[0]);

        check(out.find('A') != std::string::npos, "ordinary cells are written");
        check(out.find('Z') != std::string::npos, "the bottom-right cell is painted");
    }

    void test_renderer_waits_for_nonblocking_output() {
        int fds[2] = {-1, -1};
        check(::pipe2(fds, O_CLOEXEC) == 0, "pipe for non-blocking renderer output");
        if (fds[0] < 0) {
            return;
        }

        int const flags = ::fcntl(fds[1], F_GETFL, 0);
        check(flags >= 0 && ::fcntl(fds[1], F_SETFL, flags | O_NONBLOCK) == 0, "write end is non-blocking");

        // Fill the pipe so the renderer's first write() must return EAGAIN.
        char filler[4096];
        std::memset(filler, 'F', sizeof(filler));
        while (::write(fds[1], filler, sizeof(filler)) > 0) {}

        std::string captured;
        std::thread reader([&captured, fd = fds[0]] {
            char    buffer[4096];
            ssize_t count = 0;
            while ((count = ::read(fd, buffer, sizeof(buffer))) > 0) {
                captured.append(buffer, static_cast<std::size_t>(count));
            }
        });

        screen frame(10, 3);
        frame.clear();
        frame.put(0, 0, U'A', style{});

        renderer r(color_mode::ansi16);
        r.flush(fds[1], frame, false, 0, 0);

        ::close(fds[1]);
        reader.join();
        ::close(fds[0]);

        check(captured.find('A') != std::string::npos, "flush drains a full non-blocking output buffer");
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
        check(saw_code, "markdown colors inline code");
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

    bool any_span_bg(std::vector<styled_line> const& lines, color const& bg) {
        for (auto const& line : lines) {
            for (auto const& span : line.spans) {
                if (span.st.bg == bg) {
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
        check(any_span(lists, th.accent), "list markers are accent colored");

        auto const code      = render_markdown("```cpp\nint main() {}\n```", 40, md);
        auto const code_text = plain_text(code);
        check(code_text.find("cpp") != std::string::npos, "fence shows the language");
        check(code_text.find("int main() {}") != std::string::npos, "code line is preserved");
        check(any_span(code, th.code_fg), "code block uses the code color");

        auto const quote      = render_markdown("> quoted **text**", 40, md);
        auto const quote_text = plain_text(quote);
        check(quote_text.find("│ quoted") != std::string::npos, "blockquote gets a bar");
        check(any_span(quote, th.quote), "blockquote uses the quote color");

        auto const link      = render_markdown("see [docs](https://example.com)", 40, md);
        auto const link_text = plain_text(link);
        check(link_text.find("docs") != std::string::npos, "link label is rendered");
        check(link_text.find("https://example.com") != std::string::npos, "link target is shown");
        check(any_span(link, th.link), "link uses the link color");

        auto const rule = render_markdown("---", 20, md);
        check(plain_text(rule).find("─") != std::string::npos, "horizontal rule is drawn");

        auto const table      = render_markdown("| a | b |\n| --- | ---: |\n| 1 | 2 |", 40, md);
        auto const table_text = plain_text(table);
        check(table_text.find("┌") != std::string::npos, "table gets a top border");
        check(table_text.find('a') != std::string::npos && table_text.find('2') != std::string::npos,
              "table keeps header and body cells");

        auto const inline_table = render_markdown(
          "| **bold** | `code` | <badge color=\"success\">ok</badge> |\n"
          "| --- | --- | --- |\n"
          "| a \\| b | `x|y` | plain |",
          60,
          md);
        auto const inline_table_text = plain_text(inline_table);
        check(inline_table_text.find("**") == std::string::npos, "table cells parse inline markdown");
        check(inline_table_text.find("<badge") == std::string::npos, "table cells parse badges");
        check(inline_table_text.find("a | b") != std::string::npos, "escaped pipes stay inside a cell");
        check(inline_table_text.find("x|y") != std::string::npos, "pipes inside code spans stay in the cell");
        check(any_span(inline_table, th.code_fg), "table cells style inline code");
        check(any_span_bg(inline_table, th.success), "table cells render badge backgrounds");
        bool saw_bold_cell = false;
        for (auto const& line : inline_table) {
            for (auto const& span : line.spans) {
                if ((span.st.attrs & attr_bold) != 0 && span.text.find("bold") != std::string::npos) {
                    saw_bold_cell = true;
                }
            }
        }
        check(saw_bold_cell, "table cells keep bold styling");

        auto const wrapped_table =
          render_markdown("| name | description |\n| --- | --- |\n| widget | a long description that wraps |", 24, md);
        auto const wrapped_text = plain_text(wrapped_table);
        check(wrapped_text.find("widget") != std::string::npos, "wrapped table keeps the first column");
        check(wrapped_text.find("description") != std::string::npos && wrapped_text.find("wraps") != std::string::npos,
              "wrapped table keeps all cell text");
        check(plain_text(render_markdown("| a | b |\n| --- | --- |\n| 1 | 2 |", 60, md)).find('|') == std::string::npos,
              "table rows use box borders instead of literal pipes");

        auto const inline_only = render_inline("- **x** and `y`", 40, md, th.base());
        auto const inline_text = plain_text(inline_only);
        check(inline_text.find("- ") != std::string::npos, "inline renderer leaves block markers literal");
        check(inline_text.find("**") == std::string::npos, "inline renderer consumes emphasis markers");
        check(any_span(inline_only, th.code_fg), "inline renderer colors code");

        auto const bold_mid = render_markdown("**test**ing", 40, md);
        check(plain_text(bold_mid).find("**") == std::string::npos, "bold markers inside a word are consumed");

        auto const badge = render_markdown("status: <badge color=\"success\">No changes requested</badge>", 60, md);
        auto const badge_text = plain_text(badge);
        check(badge_text.find("No changes requested") != std::string::npos, "badge shows its label");
        check(badge_text.find("<badge") == std::string::npos, "badge markup is consumed");
        bool saw_success_badge = false;
        for (auto const& line : badge) {
            for (auto const& span : line.spans) {
                if (span.st.bg == th.success && span.text.find("No changes requested") != std::string::npos) {
                    saw_success_badge = true;
                }
            }
        }
        check(saw_success_badge, "badge uses its requested color");

        auto const error_badge = render_inline("<badge color='error'>failed</badge>", 40, md, th.base());
        check(any_span_bg(error_badge, th.error), "inline renderer supports badges");
        auto const unknown_badge = render_markdown("<badge color=\"nope\">plain</badge>", 40, md);
        check(any_span_bg(unknown_badge, th.muted), "unknown badge colors fall back to neutral");
        auto const literal_badge = render_markdown("<badge color=\"success\">unclosed", 40, md);
        check(plain_text(literal_badge).find("<badge") != std::string::npos, "malformed badge stays literal");
    }

} // namespace

int main() {
    (void) std::setlocale(LC_ALL, "");
    test_put_and_text();
    test_wide_glyph();
    test_fill_and_lines();
    test_utf8_roundtrip();
    test_wrap();
    test_renderer_writes_bottom_right();
    test_renderer_waits_for_nonblocking_output();
    test_markdown();
    test_markdown_blocks();
    return failures == 0 ? 0 : 1;
}
