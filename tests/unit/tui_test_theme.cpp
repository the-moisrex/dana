#include "../../tui/terminal/keys.hpp"
#include "../../tui/terminal/palette.hpp"
#include "../../tui/ui/theme.hpp"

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

    void test_parse_osc_color() {
        auto const long_form = parse_osc_color("rgb:1e1e/1e1e/2e2e");
        check(long_form && *long_form == color::rgb(0x1e, 0x1e, 0x2e), "4-digit OSC colors are parsed");

        auto const short_form = parse_osc_color("rgb:ff/00/80");
        check(short_form && *short_form == color::rgb(0xff, 0x00, 0x80), "2-digit OSC colors are parsed");

        auto const hash_form = parse_osc_color("#123456");
        check(hash_form && *hash_form == color::rgb(0x12, 0x34, 0x56), "hash colors are parsed");

        check(!parse_osc_color("rgb:zz/00/00"), "invalid hex is rejected");
        check(!parse_osc_color("rgb:00/00"), "missing channel is rejected");
    }

    void test_consume_palette_responses() {
        terminal_palette palette;
        std::string      pending =
          "\x1b]10;rgb:e0e0/e0e0/e0e0\x07\x1b]11;rgb:1010/1010/1818\x1b\\\x1b]4;1;rgb:ff00/0000/0000\x07";
        consume_palette_responses(pending, palette);
        check(palette.fg && *palette.fg == color::rgb(0xe0, 0xe0, 0xe0), "OSC 10 sets the foreground");
        check(palette.bg && *palette.bg == color::rgb(0x10, 0x10, 0x18), "OSC 11 sets the background");
        check(palette.ansi[1] && *palette.ansi[1] == color::rgb(0xff, 0x00, 0x00), "OSC 4 sets an ANSI palette entry");
        check(pending.empty(), "complete replies are consumed");

        terminal_palette partial_palette;
        std::string      partial = "\x1b]4;2;rgb:0000/ffff/0000";
        consume_palette_responses(partial, partial_palette);
        check(!partial_palette.ansi[2], "an incomplete reply is not applied yet");
        check(partial == "\x1b]4;2;rgb:0000/ffff/0000", "an incomplete reply stays buffered");
        partial += "\x07";
        consume_palette_responses(partial, partial_palette);
        check(partial_palette.ansi[2] && *partial_palette.ansi[2] == color::rgb(0x00, 0xff, 0x00),
              "the buffered reply applies once terminated");
        check(partial.empty(), "the buffer drains after the reply completes");
    }

    void test_terminal_theme_derivation() {
        terminal_palette palette;
        palette.fg      = color::rgb(0xe0, 0xe0, 0xe0);
        palette.bg      = color::rgb(0x10, 0x10, 0x18);
        palette.ansi[1] = color::rgb(0xf0, 0x40, 0x40);
        palette.ansi[2] = color::rgb(0x40, 0xd0, 0x40);
        palette.ansi[3] = color::rgb(0xf0, 0xc0, 0x40);
        palette.ansi[4] = color::rgb(0x40, 0x80, 0xf0);
        palette.ansi[5] = color::rgb(0xc0, 0x60, 0xe0);
        palette.ansi[6] = color::rgb(0x40, 0xc0, 0xd0);

        auto const derived = make_terminal_theme(palette);
        check(derived.bg == *palette.bg, "terminal theme uses the queried background");
        check(derived.fg == *palette.fg, "terminal theme uses the queried foreground");
        check(derived.surface != derived.bg, "surface is derived from the terminal background");
        check(derived.panel != derived.bg, "panel is derived from the terminal background");
        check(derived.error == *palette.ansi[1], "error maps to ANSI red");
        check(derived.success == *palette.ansi[2], "success maps to ANSI green");
        check(derived.warning == *palette.ansi[3], "warning maps to ANSI yellow");
        check(derived.accent == *palette.ansi[4], "accent maps to ANSI blue");
        check(derived.user == *palette.ansi[5], "user maps to ANSI magenta");
        check(derived.code_fg == *palette.ansi[6], "code maps to ANSI cyan");

        terminal_palette empty;
        auto const       fallback = make_terminal_theme(empty);
        check(fallback.bg == color::def(), "fallback theme leaves the background to the terminal");
        check(fallback.fg == color::def(), "fallback theme leaves the foreground to the terminal");
        check(fallback.accent == color::idx(4), "fallback theme maps accent to ANSI blue");
        check(fallback.error == color::idx(1), "fallback theme maps error to ANSI red");
        check(fallback.success == color::idx(2), "fallback theme maps success to ANSI green");
    }

    void test_terminal_is_default() {
        check(default_theme_name() == "terminal", "the terminal theme is the default");
        check(has_theme("terminal"), "the terminal theme is registered");
        check(all_themes().size() >= 6, "the built-in themes are still available");
        auto const th       = make_theme();
        auto const expected = make_terminal_theme(current_terminal_palette());
        check(th.bg == expected.bg && th.fg == expected.fg && th.accent == expected.accent,
              "make_theme() resolves the terminal theme");
    }

    void test_decoder_swallows_osc_replies() {
        key_decoder decoder;
        auto        events = decoder.feed(
          "\x1b]11;rgb:0000/0000/0000\x07"
          "a");
        check(events.size() == 1 && events[0].kind == key_kind::character && events[0].ch == U'a',
              "a BEL-terminated OSC reply is swallowed before the next key");

        key_decoder decoder2;
        auto        events2 = decoder2.feed("\x1b]4;1;rgb:ff00/0000/0000\x1b\\b");
        check(events2.size() == 1 && events2[0].kind == key_kind::character && events2[0].ch == U'b',
              "an ST-terminated OSC reply is swallowed before the next key");
    }

} // namespace

int main() {
    test_parse_osc_color();
    test_consume_palette_responses();
    test_terminal_theme_derivation();
    test_terminal_is_default();
    test_decoder_swallows_osc_replies();
    return failures == 0 ? 0 : 1;
}
