#include "../../types.hpp"
#include "../../ui/element.hpp"
#include "../app.hpp"
#include "../detail/formatting.hpp"
#include "helpers.hpp"

#include <algorithm>

namespace dana::tui {

    void app::build_history(screen& target, int width, int height) {
        int const panel_w   = std::min(70, std::max(1, width - 4));
        int const content_w = std::max(1, panel_w - 4);

        styled_line query;
        query.append("> ", theme_.accent_style().with_bg(theme_.panel));
        query.append(history_query_.empty() ? "search history" : history_query_,
                     history_query_.empty() ? theme_.dim().with_bg(theme_.panel) : theme_.base().with_bg(theme_.panel));

        std::vector<std::string> labels;
        labels.reserve(history_matches_.size());
        for (std::size_t const index : history_matches_) {
            labels.push_back(detail::history_label(history_entries_.at(index).text));
        }

        int const max_rows = 10;
        int const count    = std::min<int>(static_cast<int>(labels.size()), max_rows);
        int       offset   = 0;
        if (history_cursor_ >= count) {
            offset = history_cursor_ - count + 1;
        }

        std::vector<styled_line> rows;
        if (labels.empty()) {
            std::string label = "(no matching history)";
            int const   used  = visible_width(label);
            if (used < content_w) {
                label.append(static_cast<std::size_t>(content_w - used), ' ');
            }
            styled_line line;
            line.append(label, theme_.dim().with_bg(theme_.panel));
            rows.push_back(std::move(line));
        } else {
            for (int row = 0; row < count; ++row) {
                std::string label = detail::clip_to_width(
                  labels.at(static_cast<std::size_t>(offset) + static_cast<std::size_t>(row)),
                  content_w);
                int const used = visible_width(label);
                if (used < content_w) {
                    label.append(static_cast<std::size_t>(content_w - used), ' ');
                }
                style const text_style =
                  offset + row == history_cursor_ ? theme_.base().with_bg(theme_.selection) : theme_.panel_style();
                styled_line line;
                line.append(label, text_style);
                rows.push_back(std::move(line));
            }
        }

        element content = box(direction::vertical, {text({query}, 1, 0), text(std::move(rows), 0, 1)}, 0, 1);
        content.pad_x   = 1;
        content.pad_y   = 1;

        element panel = box(direction::vertical, {std::move(content)}, 0, 1);
        panel.border  = true;
        panel.title   = "History";
        panel.st      = theme_.panel_style();

        int const panel_h = std::min(18, std::max(1, height - 4));
        int const pos_x   = (width - panel_w) / 2;
        int const pos_y   = (height - panel_h) / 2;
        layout(panel, rect{.x = pos_x, .y = pos_y, .w = panel_w, .h = panel_h});
        paint(panel, target);
    }

    bool app::handle_history_key(key_event const& event) {
        int const count = static_cast<int>(history_matches_.size());
        if (event.kind == key_kind::up) {
            history_cursor_ = std::max(0, history_cursor_ - 1);
            return true;
        }
        if (event.kind == key_kind::down) {
            history_cursor_ = std::min(std::max(0, count - 1), history_cursor_ + 1);
            return true;
        }
        if (event.kind == key_kind::enter) {
            apply_history_match();
            return true;
        }
        if (event.kind == key_kind::backspace) {
            if (!history_query_.empty()) {
                history_query_.pop_back();
                history_cursor_ = 0;
                refresh_history_matches();
            }
            return true;
        }
        // Ctrl+R again walks to the next match, like a shell.
        if (event.kind == key_kind::character && (event.mods & mod_ctrl) != 0 && (event.ch == U'r' || event.ch == U'R'))
        {
            if (count > 0) {
                history_cursor_ = (history_cursor_ + 1) % count;
            }
            return true;
        }
        if (event.kind == key_kind::character && event.mods == 0) {
            history_query_  += encode_utf8(event.ch);
            history_cursor_  = 0;
            refresh_history_matches();
            return true;
        }
        return true;
    }

} // namespace dana::tui
