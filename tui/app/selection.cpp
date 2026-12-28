#include "../../core/strings.hpp"
#include "../text.hpp"
#include "app.hpp"
#include "detail/formatting.hpp"

namespace dana::tui {

    void app::clear_selection() {
        selecting_          = false;
        has_selection_      = false;
        selection_anchor_x_ = 0;
        selection_anchor_y_ = 0;
        selection_focus_x_  = 0;
        selection_focus_y_  = 0;
    }

    void app::begin_selection(int pos_x, int pos_y) {
        selecting_          = true;
        has_selection_      = true;
        selection_anchor_x_ = pos_x;
        selection_anchor_y_ = pos_y;
        selection_focus_x_  = pos_x;
        selection_focus_y_  = pos_y;
    }

    void app::update_selection(int pos_x, int pos_y) {
        if (!selecting_) {
            return;
        }
        selection_focus_x_ = pos_x;
        selection_focus_y_ = pos_y;
        has_selection_     = true;
    }

    void app::finish_selection() {
        if (!selecting_) {
            return;
        }
        selecting_ = false;
        // A click without a drag is not a selection.
        if (selection_anchor_x_ == selection_focus_x_ && selection_anchor_y_ == selection_focus_y_) {
            clear_selection();
            return;
        }
        copy_selection();
    }

    void app::copy_selection() {
        auto const text = selected_text();
        if (text.empty()) {
            clear_selection();
            return;
        }
        copy_text(text);
    }

    void app::copy_text(std::string const& text) {
        if (text.empty()) {
            return;
        }
        // OSC 52: ask the terminal to put the text on the system clipboard. It
        // works over SSH and needs no external helper, which keeps the TUI free
        // of engine/clipboard dependencies.
        term_->write("\x1b]52;c;" + detail::base64_encode(text) + "\x07");
        status_ = "copied " + std::to_string(text.size()) + " bytes";
    }

    void app::copy_all() {
        copy_text(transcript_text());
    }

    std::string app::transcript_text() const {
        std::string out;
        for (std::size_t index = 0; index < last_transcript_.size(); ++index) {
            std::string text;
            for (auto const& span : last_transcript_.at(index).spans) {
                text += span.text;
            }
            std::string piece = detail::slice_columns(text, 3, term_->width());
            while (!piece.empty() && (piece.back() == ' ' || piece.back() == '\t')) {
                piece.pop_back();
            }
            out += piece;
            if (index + 1 != last_transcript_.size()) {
                out += '\n';
            }
        }
        while (!out.empty() && out.back() == '\n') {
            out.pop_back();
        }
        return out;
    }

    std::string app::selected_text() const {
        if (!has_selection_ || last_body_height_ <= 0) {
            return {};
        }

        int x_begin = selection_anchor_x_;
        int y_begin = selection_anchor_y_;
        int x_end   = selection_focus_x_;
        int y_end   = selection_focus_y_;
        if (y_begin > y_end || (y_begin == y_end && x_begin > x_end)) {
            std::swap(x_begin, x_end);
            std::swap(y_begin, y_end);
        }

        int const body_begin = last_body_top_;
        int const body_end   = last_body_top_ + last_body_height_ - 1;
        y_begin              = std::clamp(y_begin, body_begin, body_end);
        y_end                = std::clamp(y_end, body_begin, body_end);

        auto const& lines = last_transcript_;
        std::string out;
        for (int pos_y = y_begin; pos_y <= y_end; ++pos_y) {
            int const index = last_transcript_start_ + (pos_y - last_body_top_);
            if (index < 0 || std::cmp_greater_equal(index, lines.size())) {
                continue;
            }
            std::string text;
            for (auto const& span : lines.at(static_cast<std::size_t>(index)).spans) {
                text += span.text;
            }

            // Every transcript row starts with a three-cell gutter (the accent
            // bar plus its inset, or plain spaces), so a selection that starts
            // at the left edge copies the content without the decoration.
            int const   start_column = std::max(pos_y == y_begin ? x_begin : 0, 3);
            int const   end_column   = pos_y == y_end ? x_end + 1 : std::max(start_column, term_->width());
            std::string piece        = detail::slice_columns(text, start_column, end_column);
            while (!piece.empty() && (piece.back() == ' ' || piece.back() == '\t')) {
                piece.pop_back();
            }
            out += piece;
            if (pos_y != y_end) {
                out += '\n';
            }
        }
        return out;
    }

    void app::paint_selection(screen& target) const {
        if (!has_selection_ || last_body_height_ <= 0) {
            return;
        }

        int x_begin = selection_anchor_x_;
        int y_begin = selection_anchor_y_;
        int x_end   = selection_focus_x_;
        int y_end   = selection_focus_y_;
        if (y_begin > y_end || (y_begin == y_end && x_begin > x_end)) {
            std::swap(x_begin, x_end);
            std::swap(y_begin, y_end);
        }

        int const body_begin = last_body_top_;
        int const body_end   = last_body_top_ + last_body_height_ - 1;
        y_begin              = std::clamp(y_begin, body_begin, body_end);
        y_end                = std::clamp(y_end, body_begin, body_end);

        for (int pos_y = y_begin; pos_y <= y_end; ++pos_y) {
            int const begin = pos_y == y_begin ? x_begin : 0;
            int const end   = pos_y == y_end ? x_end : target.width() - 1;
            for (int pos_x = std::max(0, begin); pos_x <= end && pos_x < target.width(); ++pos_x) {
                target.at(pos_x, pos_y).st.attrs |= attr_reverse;
            }
        }
    }

} // namespace dana::tui
