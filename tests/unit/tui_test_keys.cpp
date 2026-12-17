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

        events = decoder.feed("\x1b[9;5u");
        check(events.size() == 1 && events[0].kind == key_kind::tab && events[0].mods == mod_ctrl,
              "CSI 9;5u is Ctrl+Tab");
        events = decoder.feed("\x1b[9;6u");
        check(events.size() == 1 && events[0].kind == key_kind::backtab && events[0].mods == (mod_ctrl | mod_shift),
              "CSI 9;6u is Ctrl+Shift+Tab");
        events = decoder.feed("\x1b[27;5;9~");
        check(events.size() == 1 && events[0].kind == key_kind::tab && events[0].mods == mod_ctrl,
              "modifyOtherKeys Ctrl+Tab");
        events = decoder.feed("\x1b[27;6;9~");
        check(events.size() == 1 && events[0].kind == key_kind::backtab && events[0].mods == (mod_ctrl | mod_shift),
              "modifyOtherKeys Ctrl+Shift+Tab");

        events = decoder.feed("\x1b[97u");
        check(events.size() == 1 && events[0].kind == key_kind::character, "CSI 97u is a character");
        check(events.size() == 1 && events[0].ch == U'a', "CSI u keeps the codepoint");

        // Legacy fallbacks: Alt+Enter is ESC CR, and Ctrl+J is LF.
        events = decoder.feed("\x1b\r");
        check(events.size() == 1 && events[0].kind == key_kind::enter, "ESC CR is Alt+Enter");
        check(events.size() == 1 && events[0].mods == mod_alt, "ESC CR carries Alt");

        events = decoder.feed("\n");
        check(events.size() == 1 && events[0].kind == key_kind::enter, "LF is an enter event");
        check(events.size() == 1 && events[0].mods == mod_ctrl, "LF carries Ctrl (Ctrl+J)");

        events = decoder.feed("\r");
        check(events.size() == 1 && events[0].kind == key_kind::enter, "CR is plain Enter");
        check(events.size() == 1 && events[0].mods == 0, "plain Enter has no modifiers");

        // Backspace variants: DEL is plain, BS is Ctrl+Backspace, ESC DEL is Alt.
        events = decoder.feed("\x7f");
        check(events.size() == 1 && events[0].kind == key_kind::backspace, "DEL is Backspace");
        check(events.size() == 1 && events[0].mods == 0, "DEL carries no modifiers");

        events = decoder.feed("\x08");
        check(events.size() == 1 && events[0].kind == key_kind::backspace, "BS is Ctrl+Backspace");
        check(events.size() == 1 && events[0].mods == mod_ctrl, "BS carries Ctrl");

        events = decoder.feed("\x1b\x7f");
        check(events.size() == 1 && events[0].kind == key_kind::backspace, "ESC DEL is Alt+Backspace");
        check(events.size() == 1 && events[0].mods == mod_alt, "ESC DEL carries Alt");

        events = decoder.feed("\x1b[127;5u");
        check(events.size() == 1 && events[0].kind == key_kind::backspace, "CSI u Ctrl+Backspace");
        check(events.size() == 1 && events[0].mods == mod_ctrl, "CSI u Ctrl+Backspace keeps Ctrl");

        events = decoder.feed("\x1b[127;3u");
        check(events.size() == 1 && events[0].kind == key_kind::backspace, "CSI u Alt+Backspace");
        check(events.size() == 1 && events[0].mods == mod_alt, "CSI u Alt+Backspace keeps Alt");

        events = decoder.feed("\x1b[27;5;127~");
        check(events.size() == 1 && events[0].kind == key_kind::backspace, "modifyOtherKeys Ctrl+Backspace");
        check(events.size() == 1 && events[0].mods == mod_ctrl, "modifyOtherKeys Ctrl+Backspace keeps Ctrl");

        // Ctrl+letter must survive both extended encodings.
        events = decoder.feed("\x1b[112;5u");
        check(events.size() == 1 && events[0].kind == key_kind::character, "CSI u Ctrl+P is a character");
        check(events.size() == 1 && events[0].ch == U'p' && events[0].mods == mod_ctrl, "CSI u Ctrl+P keeps Ctrl");

        events = decoder.feed("\x1b[27;5;112~");
        check(events.size() == 1 && events[0].kind == key_kind::character, "modifyOtherKeys Ctrl+P is a character");
        check(events.size() == 1 && events[0].ch == U'p' && events[0].mods == mod_ctrl,
              "modifyOtherKeys Ctrl+P keeps Ctrl");

        // Kitty adds caps/num lock bits to the modifier bitmask (128 = Num Lock).
        events = decoder.feed("\x1b[112;133u");
        check(events.size() == 1 && events[0].ch == U'p' && events[0].mods == mod_ctrl,
              "Ctrl+P survives the Num Lock bit");

        events = decoder.feed("\x1b[13;130u");
        check(events.size() == 1 && events[0].kind == key_kind::enter && events[0].mods == mod_shift,
              "Shift+Enter survives the Num Lock bit");

        events = decoder.feed("\x1b[13;131u");
        check(events.size() == 1 && events[0].kind == key_kind::enter && events[0].mods == mod_alt,
              "Alt+Enter survives the Num Lock bit");
    }

    void test_incomplete_sequence() {
        key_decoder decoder;
        auto        events = decoder.feed("\x1b[");
        check(events.empty(), "incomplete CSI waits");
        events = decoder.feed("A");
        check(events.size() == 1 && events[0].kind == key_kind::up, "completion yields Up");
    }

    void test_split_alt_sequences() {
        // Terminal input is asynchronous: ESC and the following byte can land
        // in separate reads. A lone ESC must wait for the next byte rather than
        // being emitted immediately as Escape.
        key_decoder decoder;
        auto        events = decoder.feed("\x1b");
        check(events.empty(), "a lone ESC waits for the next byte");
        check(decoder.pending_escape(), "the decoder reports the deferred ESC");

        events = decoder.feed("\x7f");
        check(events.size() == 1 && events[0].kind == key_kind::backspace, "split ESC DEL is Alt+Backspace");
        check(events.size() == 1 && events[0].mods == mod_alt, "split ESC DEL carries Alt");
        check(!decoder.pending_escape(), "the deferred ESC is consumed");

        events = decoder.feed("\x1b");
        check(events.empty(), "a second lone ESC waits too");
        events = decoder.feed("\x08");
        check(events.size() == 1 && events[0].kind == key_kind::backspace, "split ESC BS is Alt+Backspace");
        check(events.size() == 1 && events[0].mods == mod_alt, "split ESC BS carries Alt");

        // A standalone Escape is emitted only once the timeout flushes it.
        events = decoder.feed("\x1b");
        check(events.empty(), "standalone ESC is deferred");
        events = decoder.flush_pending();
        check(events.size() == 1 && events[0].kind == key_kind::escape, "flush emits the deferred Escape");
        check(!decoder.pending_escape(), "nothing is left pending after a flush");
        check(decoder.flush_pending().empty(), "a second flush is empty");

        // Double Escape is two Escape presses, not Alt+Escape: the first is
        // emitted at once and the second is deferred like any lone ESC.
        events = decoder.feed("\x1b\x1b");
        check(events.size() == 1 && events[0].kind == key_kind::escape, "ESC ESC emits an Escape immediately");
        events = decoder.flush_pending();
        check(events.size() == 1 && events[0].kind == key_kind::escape, "the second ESC of ESC ESC flushes as Escape");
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
    test_split_alt_sequences();
    test_paste();
    test_mouse();
    test_utf8();
    return failures == 0 ? 0 : 1;
}
