#include "../../ui/element.hpp"
#include "../app.hpp"
#include "../detail/formatting.hpp"
#include "layout.hpp"

namespace dana::tui {

    namespace {

        constexpr int kGitRefreshFrames = 120;

        constexpr std::array<std::string_view, 10> kSpinnerFrames = {"⠋", "⠙", "⠹", "⠸", "⠼", "⠴", "⠦", "⠧", "⠇", "⠏"};

    } // namespace

    void app::render(screen& target, int& cursor_x, int& cursor_y, bool& cursor_visible) {
        int const width  = target.width();
        int const height = target.height();
        if (width <= 0 || height <= 0) {
            cursor_visible = false;
            return;
        }

        spinner_ = (spinner_ + 1) % static_cast<int>(kSpinnerFrames.size());

        // Refresh the git badge at most every ~4 seconds (the loop renders at
        // ~30 fps) so libgit2 never runs on every frame.
        if (git_refresh_in_ <= 0) {
            refresh_git();
            git_refresh_in_ = kGitRefreshFrames;
        } else {
            --git_refresh_in_;
        }

        auto      header_view    = header_lines(width);
        int const header_h       = static_cast<int>(header_view.size());
        auto      status_view    = status_lines();
        int const status_h       = static_cast<int>(status_view.size());
        auto      composer_view  = composer_lines(width);
        int const composer_total = static_cast<int>(composer_view.size());
        int const composer_h     = std::clamp(composer_total, 3, 10);
        auto      script_view    = script_lines(std::max(1, width - 4));
        int const script_h       = static_cast<int>(script_view.size());
        auto      hint_view      = hint_lines(width);
        int const hint_h         = static_cast<int>(hint_view.size());
        int const body_h         = std::max(0, height - header_h - status_h - script_h - hint_h - composer_h);

        element header = text(std::move(header_view), header_h, 0);
        header.wrap    = false;
        header.st      = theme_.panel_style();

        auto transcript = transcript_lines(width, &last_line_hits_);
        max_scroll_     = std::max(0, static_cast<int>(transcript.size()) - body_h);

        // A drag held above or below the transcript scrolls it a few rows per
        // frame. The anchor moves with the text, so the selection keeps starting
        // at the same line while the view slides underneath it.
        if (selecting_ && overlay_ == overlay::none && body_h > 0) {
            int const top    = header_h;
            int const bottom = header_h + body_h - 1;
            int       delta  = 0;
            if (selection_focus_y_ < top) {
                delta = std::clamp(top - selection_focus_y_, 1, 4);
            } else if (selection_focus_y_ > bottom) {
                delta = -std::clamp(selection_focus_y_ - bottom, 1, 4);
            }
            if (delta != 0) {
                int const before     = scroll_;
                scroll_              = std::clamp(scroll_ + delta, 0, max_scroll_);
                selection_anchor_y_ += scroll_ - before;
            }
        }

        scroll_ = std::clamp(scroll_, 0, max_scroll_);
        if (scroll_ != last_scroll_) {
            redraw_      = true;
            last_scroll_ = scroll_;
        }

        // Remember where the transcript landed so a mouse selection can be
        // mapped back to its lines when the button is released.
        last_body_top_         = header_h;
        last_body_height_      = body_h;
        last_transcript_start_ = std::max(0, static_cast<int>(transcript.size()) - body_h - scroll_);
        last_transcript_       = transcript;

        element body     = text(std::move(transcript), 0, 1);
        body.scroll      = scroll_;
        body.bottom      = true;
        body.wrap        = false;
        element body_box = box(direction::vertical, {std::move(body)}, 0, 1);
        body_box.pad_x   = 0;
        body_box.st      = theme_.base();

        element script     = text(std::move(script_view), script_h, 0);
        element script_box = box(direction::vertical, {std::move(script)}, script_h, 0);
        script_box.pad_x   = 2;
        script_box.st      = theme_.panel_style();

        element hint = text(std::move(hint_view), hint_h, 0);
        hint.wrap    = false;
        hint.st      = theme_.base();

        // The composer is painted as a chat block: the accent bar is column 0,
        // the inset is two cells, so its text starts at column 3 and is
        // `width - 3` cells wide. The cursor must use the same origin and wrap
        // width as the painted text, otherwise it trails the insertion point.
        int const composer_content_w           = std::max(1, width - 3);
        auto const [cursor_row, cursor_column] = composer_.cursor_row_col(composer_content_w);
        // Keep the cursor line inside the clamped composer window. The first
        // painted line is the block's blank top padding, so the cursor sits on
        // view line `1 + cursor_row`.
        int composer_start                     = 0;
        if (composer_total > composer_h) {
            composer_start = std::clamp(1 + cursor_row - composer_h + 1, 0, composer_total - composer_h);
        }

        element composer = text(std::move(composer_view), composer_h, 0);
        composer.wrap    = false;
        composer.scroll  = composer_start;
        composer.st      = theme_.surface_style();

        element status = text(std::move(status_view), status_h, 0);
        status.st      = theme_.panel_style();

        std::vector<element> children;
        // A zero-height element is treated as flexible by `layout`, so an empty
        // header would steal half the body space and push the transcript into
        // the middle. Only add it when it actually has rows.
        if (header_h > 0) {
            children.push_back(std::move(header));
        }
        children.push_back(std::move(body_box));
        if (script_h > 0) {
            children.push_back(std::move(script_box));
        }
        if (hint_h > 0) {
            children.push_back(std::move(hint));
        }
        children.push_back(std::move(composer));
        children.push_back(std::move(status));

        element root = box(direction::vertical, std::move(children), height, 1);
        root.st      = theme_.base();
        layout(root, rect{.x = 0, .y = 0, .w = width, .h = height});
        paint(root, target);
        paint_selection(target);

        // The composer is painted as a chat block: the accent bar is column 0,
        // the inset is two cells, so its text starts at column 3 and is
        // `width - 3` cells wide. The cursor must use the same origin and wrap
        // width as the painted text, otherwise it trails the insertion point.
        int const composer_y = header_h + body_h + script_h + hint_h;
        cursor_x             = std::clamp(3 + cursor_column, 3, std::max(3, width - 1));
        cursor_y             = std::clamp(composer_y + 1 + cursor_row - composer_start,
                                          composer_y + 1,
                                          std::max(composer_y + 1, height - status_h - 1));
        cursor_visible       = overlay_ == overlay::none;

        build_completions(target, width, height, composer_y);
        build_overlay(target, width, height);
    }

} // namespace dana::tui
