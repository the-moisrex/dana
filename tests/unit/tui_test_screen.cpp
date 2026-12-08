#include "../../tui/screen/screen.hpp"
#include "../../tui/text.hpp"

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
        auto const lines = markdown_lines("# Title\n\n`code` and **bold**", 40, style{}, style{}, color::rgb(1, 2, 3));
        check(!lines.empty(), "markdown produced lines");
        bool saw_bold = false;
        for (auto const& line : lines) {
            for (auto const& span : line.spans) {
                if ((span.st.attrs & attr_bold) != 0) {
                    saw_bold = true;
                }
            }
        }
        check(saw_bold, "markdown keeps bold styling");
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
    return failures == 0 ? 0 : 1;
}
