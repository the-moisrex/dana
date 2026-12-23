#pragma once

// The composer's text buffer: a UTF-8 string with a byte-offset cursor, word
// motions, history and a row/column mapping for cursor placement.

#include "../types.hpp"

#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace dana::tui {

    class input {
      public:
        [[nodiscard]] std::string const& text() const {
            return text_;
        }

        [[nodiscard]] std::size_t cursor() const {
            return cursor_;
        }

        [[nodiscard]] bool empty() const {
            return text_.empty();
        }

        void set_text(std::string value);
        void clear();

        void insert(std::string_view utf8);
        void newline();
        bool backspace();
        // Delete the word before the cursor (Ctrl+Backspace / Alt+Backspace).
        bool backspace_word();
        bool delete_forward();

        void move_left(bool word = false);
        void move_right(bool word = false);
        void move_up(int width);
        void move_down(int width);
        void home();
        void end();
        void set_cursor(std::size_t offset);
        void replace_range(std::size_t begin, std::size_t end, std::string_view utf8);

        void history_add(std::string value);
        void history_set(std::vector<std::string> values);
        bool history_prev();
        bool history_next();
        void history_jump(std::size_t index);

        // True while Up/Down is walking the history rather than the buffer.
        [[nodiscard]] bool history_active() const {
            return history_index_ >= 0;
        }

        [[nodiscard]] std::vector<std::string> const& history() const {
            return history_;
        }

        [[nodiscard]] std::pair<int, int> cursor_row_col(int width) const;
        [[nodiscard]] int                 row_count(int width) const;

      private:
        [[nodiscard]] std::size_t offset_at(int row, int column, int width) const;

        std::string              text_;
        std::size_t              cursor_ = 0;
        std::vector<std::string> history_;
        int                      history_index_ = -1;
        std::string              draft_;
    };

} // namespace dana::tui
