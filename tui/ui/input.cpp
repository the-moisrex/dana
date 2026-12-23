#include "input.hpp"

#include "core/strings.hpp"

#include <algorithm>
#include <cctype>
#include <string>
#include <string_view>

namespace dana::tui {

    namespace {

        using dana::text::is_space;

    } // namespace

    void input::set_text(std::string value) {
        text_   = std::move(value);
        cursor_ = text_.size();
    }

    void input::clear() {
        text_.clear();
        cursor_ = 0;
    }

    void input::insert(std::string_view utf8) {
        text_.insert(cursor_, utf8);
        cursor_ += utf8.size();
    }

    void input::newline() {
        text_.insert(cursor_, "\n");
        ++cursor_;
    }

    bool input::backspace() {
        if (cursor_ == 0) {
            return false;
        }
        std::size_t const start = prev_codepoint(text_, cursor_);
        text_.erase(start, cursor_ - start);
        cursor_ = start;
        return true;
    }

    bool input::backspace_word() {
        if (cursor_ == 0) {
            return false;
        }
        std::size_t index = cursor_;
        while (index > 0 && is_space(text_[index - 1])) {
            index = prev_codepoint(text_, index);
        }
        while (index > 0 && !is_space(text_[index - 1])) {
            index = prev_codepoint(text_, index);
        }
        text_.erase(index, cursor_ - index);
        cursor_ = index;
        return true;
    }

    bool input::delete_forward() {
        if (cursor_ >= text_.size()) {
            return false;
        }
        std::size_t const end = next_codepoint(text_, cursor_);
        text_.erase(cursor_, end - cursor_);
        return true;
    }

    void input::move_left(bool word) {
        if (cursor_ == 0) {
            return;
        }
        if (!word) {
            cursor_ = prev_codepoint(text_, cursor_);
            return;
        }
        std::size_t index = cursor_;
        while (index > 0 && is_space(text_[index - 1])) {
            --index;
        }
        while (index > 0 && !is_space(text_[index - 1])) {
            index = prev_codepoint(text_, index);
        }
        cursor_ = index;
    }

    void input::move_right(bool word) {
        if (cursor_ >= text_.size()) {
            return;
        }
        if (!word) {
            cursor_ = next_codepoint(text_, cursor_);
            return;
        }
        std::size_t index = cursor_;
        while (index < text_.size() && !is_space(text_[index])) {
            index = next_codepoint(text_, index);
        }
        while (index < text_.size() && is_space(text_[index])) {
            index = next_codepoint(text_, index);
        }
        cursor_ = index;
    }

    void input::move_up(int width) {
        auto const [row, column] = cursor_row_col(width);
        if (row == 0) {
            cursor_ = 0;
            return;
        }
        cursor_ = offset_at(row - 1, column, width);
    }

    void input::move_down(int width) {
        auto const [row, column] = cursor_row_col(width);
        cursor_                  = offset_at(row + 1, column, width);
    }

    void input::home() {
        std::size_t index = cursor_;
        while (index > 0 && text_[index - 1] != '\n') {
            --index;
        }
        cursor_ = index;
    }

    void input::end() {
        std::size_t index = cursor_;
        while (index < text_.size() && text_[index] != '\n') {
            ++index;
        }
        cursor_ = index;
    }

    void input::set_cursor(std::size_t offset) {
        cursor_ = std::min(offset, text_.size());
    }

    void input::replace_range(std::size_t begin, std::size_t end, std::string_view utf8) {
        begin = std::min(begin, text_.size());
        end   = std::clamp(end, begin, text_.size());
        text_.replace(begin, end - begin, utf8);
        cursor_ = begin + utf8.size();
    }

    void input::history_add(std::string value) {
        if (value.empty()) {
            return;
        }
        if (history_.empty() || history_.back() != value) {
            history_.push_back(std::move(value));
        }
        history_index_ = -1;
        draft_.clear();
    }

    void input::history_set(std::vector<std::string> values) {
        history_       = std::move(values);
        history_index_ = -1;
        draft_.clear();
    }

    bool input::history_prev() {
        if (history_.empty()) {
            return false;
        }
        if (history_index_ < 0) {
            draft_         = text_;
            history_index_ = static_cast<int>(history_.size()) - 1;
        } else if (history_index_ > 0) {
            --history_index_;
        } else {
            return false;
        }
        text_   = history_[static_cast<std::size_t>(history_index_)];
        cursor_ = text_.size();
        return true;
    }

    void input::history_jump(std::size_t index) {
        if (index >= history_.size()) {
            return;
        }
        if (history_index_ < 0) {
            draft_ = text_;
        }
        history_index_ = static_cast<int>(index);
        text_          = history_[index];
        cursor_        = text_.size();
    }

    bool input::history_next() {
        if (history_index_ < 0) {
            return false;
        }
        if (history_index_ + 1 < static_cast<int>(history_.size())) {
            ++history_index_;
            text_ = history_[static_cast<std::size_t>(history_index_)];
        } else {
            history_index_ = -1;
            text_          = draft_;
        }
        cursor_ = text_.size();
        return true;
    }

    std::pair<int, int> input::cursor_row_col(int width) const {
        int row    = 0;
        int column = 0;
        if (width <= 0) {
            width = 1;
        }
        std::size_t index = 0;
        while (index < cursor_) {
            std::size_t const      next = next_codepoint(text_, index);
            std::string_view const chunk(text_.data() + index, next - index);
            auto const             codepoints = decode_utf8(chunk);
            char32_t const         cp         = codepoints.empty() ? U' ' : codepoints.front();
            if (cp == U'\n') {
                ++row;
                column = 0;
            } else {
                int const w = codepoint_width(cp);
                if (column + w > width && column > 0) {
                    ++row;
                    column = 0;
                }
                column += w;
            }
            index = next;
        }
        return {row, column};
    }

    int input::row_count(int width) const {
        if (width <= 0) {
            width = 1;
        }
        int         row    = 0;
        int         column = 0;
        std::size_t index  = 0;
        while (index < text_.size()) {
            std::size_t const      next = next_codepoint(text_, index);
            std::string_view const chunk(text_.data() + index, next - index);
            auto const             codepoints = decode_utf8(chunk);
            char32_t const         cp         = codepoints.empty() ? U' ' : codepoints.front();
            if (cp == U'\n') {
                ++row;
                column = 0;
            } else {
                int const w = codepoint_width(cp);
                if (column + w > width && column > 0) {
                    ++row;
                    column = 0;
                }
                column += w;
            }
            index = next;
        }
        return row + 1;
    }

    std::size_t input::offset_at(int target_row, int target_column, int width) const {
        if (width <= 0) {
            width = 1;
        }
        int         row         = 0;
        int         column      = 0;
        std::size_t index       = 0;
        std::size_t best_at_row = 0;
        while (index <= text_.size()) {
            if (row == target_row) {
                if (column >= target_column) {
                    return index;
                }
                best_at_row = index;
            }
            if (index >= text_.size()) {
                break;
            }
            std::size_t const      next = next_codepoint(text_, index);
            std::string_view const chunk(text_.data() + index, next - index);
            auto const             codepoints = decode_utf8(chunk);
            char32_t const         cp         = codepoints.empty() ? U' ' : codepoints.front();
            if (cp == U'\n') {
                ++row;
                column = 0;
            } else {
                int const w = codepoint_width(cp);
                if (column + w > width && column > 0) {
                    ++row;
                    column = 0;
                }
                column += w;
            }
            index = next;
        }
        if (target_row > row) {
            return text_.size();
        }
        return best_at_row;
    }

} // namespace dana::tui
