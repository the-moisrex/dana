#include "../../types.hpp"
#include "../app.hpp"
#include "../detail/formatting.hpp"
#include "helpers.hpp"
#include "list.hpp"

#include <algorithm>
#include <cstddef>
#include <string>

namespace dana::tui {

    namespace {

        constexpr int kHistoryPanelWidth = 72;

    } // namespace

    void app::build_history(screen& target, int width, int height) {
        overlay_labels_.clear();
        overlay_labels_.reserve(history_matches_.size());
        for (std::size_t const index : history_matches_) {
            overlay_labels_.push_back(detail::history_label(history_entries_.at(index).text));
        }
        overlay_rows_.clear();
        overlay_rows_.reserve(overlay_labels_.size());
        for (auto const& label : overlay_labels_) {
            overlay_rows_.emplace_back(label);
        }

        detail::list_overlay options;
        options.title             = "History";
        options.footer            = "Enter insert · Ctrl+R next · Esc close";
        options.empty_label       = "(no matching history)";
        options.query             = history_query_;
        options.query_placeholder = "search history";
        options.rows              = overlay_rows_;
        options.lines             = &overlay_lines_;
        options.state             = &list_;
        options.panel_width       = kHistoryPanelWidth;
        options.has_query         = true;
        (void) detail::paint_list_overlay(target, width, height, options, theme_);
    }

    bool app::handle_history_key(key_event const& event) {
        int const count = static_cast<int>(history_matches_.size());
        if (detail::list_navigate(event, count, list_, detail::list_selection::single)) {
            return true;
        }
        if (event.kind == key_kind::enter) {
            apply_history_match();
            return true;
        }
        if (event.kind == key_kind::backspace) {
            if (!history_query_.empty()) {
                history_query_.pop_back();
                list_.index  = 0;
                list_.scroll = 0;
                refresh_history_matches();
            }
            return true;
        }
        // Ctrl+R again walks to the next match, like a shell.
        if (event.kind == key_kind::character && (event.mods & mod_ctrl) != 0 && (event.ch == U'r' || event.ch == U'R'))
        {
            if (count > 0) {
                list_.index = (list_.index + 1) % count;
            }
            return true;
        }
        if (event.kind == key_kind::character && event.mods == 0) {
            history_query_ += encode_utf8(event.ch);
            list_.index     = 0;
            list_.scroll    = 0;
            refresh_history_matches();
            return true;
        }
        return true;
    }

} // namespace dana::tui
