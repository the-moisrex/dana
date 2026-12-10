#include "../../tui/ui/input.hpp"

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

    void test_insert_and_backspace() {
        input editor;
        editor.insert("hello");
        check(editor.text() == "hello", "insert");
        check(editor.cursor() == 5, "cursor after insert");
        check(editor.backspace(), "backspace returns true");
        check(editor.text() == "hell", "backspace removes one codepoint");
    }

    void test_multiline_and_motion() {
        input editor;
        editor.insert("ab");
        editor.newline();
        editor.insert("cd");
        check(editor.text() == "ab\ncd", "newline inserts");
        editor.home();
        check(editor.cursor() == 3, "home goes to line start");
        editor.end();
        check(editor.cursor() == 5, "end goes to line end");
        editor.move_left();
        check(editor.cursor() == 4, "left moves one codepoint");
    }

    void test_cursor_row_col() {
        input editor;
        editor.insert("abc\ndef");
        auto const [row, column] = editor.cursor_row_col(80);
        check(row == 1 && column == 3, "cursor row/col after two lines");
    }

    void test_history() {
        input editor;
        editor.history_add("first");
        editor.history_add("second");
        check(!editor.history_active(), "history is inactive before browsing");
        check(editor.history_prev(), "history_prev works");
        check(editor.history_active(), "history becomes active while browsing");
        check(editor.text() == "second", "history starts at the newest");
        check(editor.history_prev(), "history_prev again");
        check(editor.text() == "first", "history walks back");
        check(editor.history_next(), "history_next works");
        check(editor.text() == "second", "history walks forward");
        check(editor.history_next(), "history_next past the newest restores the draft");
        check(!editor.history_active(), "history is inactive again");
        editor.history_jump(0);
        check(editor.text() == "first", "history_jump selects an entry directly");
        check(editor.history_active(), "history_jump enters history browsing");
    }

    void test_history_keeps_draft() {
        input editor;
        editor.history_add("old command");
        editor.insert("draft");
        check(editor.history_prev(), "history_prev saves the draft");
        check(editor.text() == "old command", "history replaces the draft");
        check(editor.history_next(), "history_next returns to the draft");
        check(editor.text() == "draft", "the draft is restored");
    }

    void test_row_count() {
        input editor;
        editor.insert("abc\ndef");
        check(editor.row_count(80) == 2, "row_count counts explicit lines");
        editor.clear();
        editor.insert(std::string(10, 'a'));
        check(editor.row_count(4) == 3, "row_count counts wrapped rows");
    }

    void test_utf8_motion() {
        input editor;
        editor.insert("aé");
        check(editor.cursor() == 3, "cursor is at the end of the multibyte string");
        check(editor.backspace(), "backspace on multibyte");
        check(editor.text() == "a", "multibyte removed");
        editor.insert("é");
        editor.move_left();
        check(editor.cursor() == 1, "left lands on the multibyte boundary");
    }

} // namespace

int main() {
    test_insert_and_backspace();
    test_multiline_and_motion();
    test_cursor_row_col();
    test_history();
    test_history_keeps_draft();
    test_row_count();
    test_utf8_motion();
    return failures == 0 ? 0 : 1;
}
