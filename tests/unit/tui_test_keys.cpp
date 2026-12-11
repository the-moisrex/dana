#include "../../tui/terminal/keys.hpp"

#include <print>
#include <string>
#include <string_view>
#include <vector>

using namespace dana::tui;

namespace {

    int failures = 0;

    void check(bool condition, char const* what) {
        if (!condition) {
            std::println(stderr, "FAIL: {}", what);
            ++failures;
        }
    }

    void test_plain_characters() {
        key_decoder decoder;
        auto        events = decoder.feed("a");
        check(events.size() == 1, "one character event");
        check(events.size() == 1 && events[0].kind == key_kind::character, "kind is character");
        check(events.size() == 1 && events[0].ch == U'a', "codepoint is a");
    }

    void test_control_and_special() {
        key_decoder decoder;
        auto        events = decoder.feed("\x03");
        check(events.size() == 1 && events[0].kind == key_kind::character, "ctrl+c is a character event");
        check(events.size() == 1 && events[0].ch == U'c' && events[0].mods == mod_ctrl, "ctrl+c mods/ch");

        events = decoder.feed("\x1b[A");
        check(events.size() == 1 && events[0].kind == key_kind::up, "CSI A is Up");

        events = decoder.feed("\x1b[1;5C");
        check(events.size() == 1 && events[0].kind == key_kind::right, "CSI 1;5C is Right");
        check(events.size() == 1 && events[0].mods == mod_ctrl, "CSI 1;5C carries Ctrl");

        events = decoder.feed("\x1b[3~");
        check(events.size() == 1 && events[0].kind == key_kind::del, "CSI 3~ is Delete");
    }

    void test_extended_keys() {
        key_decoder decoder;
        auto        events = decoder.feed("\x1b[13;2u");
        check(events.size() == 1 && events[0].kind == key_kind::enter, "CSI 13;2u is Shift+Enter");
        check(events.size() == 1 && events[0].mods == mod_shift, "Shift+Enter carries Shift");

        events = decoder.feed("\x1b[27;2;13~");
        check(events.size() == 1 && events[0].kind == key_kind::enter, "modifyOtherKeys Shift+Enter");
        check(events.size() == 1 && events[0].mods == mod_shift, "modifyOtherKeys carries Shift");

        events = decoder.feed("\x1b[9;2u");
        check(events.size() == 1 && events[0].kind == key_kind::backtab, "CSI 9;2u is Shift+Tab");

        events = decoder.feed("\x1b[97u");
        check(events.size() == 1 && events[0].kind == key_kind::character, "CSI 97u is a character");
        check(events.size() == 1 && events[0].ch == U'a', "CSI u keeps the codepoint");
    }

    void test_incomplete_sequence() {
        key_decoder decoder;
        auto        events = decoder.feed("\x1b[");
        check(events.empty(), "incomplete CSI waits");
        events = decoder.feed("A");
        check(events.size() == 1 && events[0].kind == key_kind::up, "completion yields Up");
    }

    void test_paste() {
        key_decoder decoder;
        auto        events = decoder.feed("\x1b[200~hello\x1b[201~");
        check(events.size() == 1, "one paste event");
        check(events.size() == 1 && events[0].kind == key_kind::paste, "kind is paste");
        check(events.size() == 1 && events[0].paste == "hello", "paste payload");
    }

    void test_mouse() {
        key_decoder decoder;
        auto        events = decoder.feed("\x1b[<0;5;7M");
        check(events.size() == 1 && events[0].kind == key_kind::mouse, "SGR mouse event");
        check(events.size() == 1 && events[0].mouse.x == 4 && events[0].mouse.y == 6, "mouse is 0-based");
        check(events.size() == 1 && events[0].mouse.press, "mouse press");
        check(events.size() == 1 && !events[0].mouse.motion, "a press is not motion");

        events = decoder.feed("\x1b[<32;9;3M");
        check(events.size() == 1 && events[0].mouse.motion, "button bit 32 marks a drag");
        check(events.size() == 1 && events[0].mouse.button == 0, "drag carries the left button");

        events = decoder.feed("\x1b[<0;9;3m");
        check(events.size() == 1 && !events[0].mouse.press, "lowercase m is release");
        check(events.size() == 1 && !events[0].mouse.motion, "release is not motion");

        events = decoder.feed("\x1b[<2;4;4M");
        check(events.size() == 1 && events[0].mouse.button == 2, "button 2 is the right button");
        check(events.size() == 1 && events[0].mouse.press, "right button press");
    }

    void test_utf8() {
        key_decoder decoder;
        auto        events = decoder.feed("é");
        check(events.size() == 1 && events[0].kind == key_kind::character, "utf8 character");
        check(events.size() == 1 && events[0].ch == U'é', "utf8 codepoint");
    }

} // namespace

int main() {
    test_plain_characters();
    test_control_and_special();
    test_extended_keys();
    test_incomplete_sequence();
    test_paste();
    test_mouse();
    test_utf8();
    return failures == 0 ? 0 : 1;
}
