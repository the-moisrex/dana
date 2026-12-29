#include "../../../core/fs.hpp"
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

        constexpr std::size_t kShortIdLength = 12;

        constexpr int kSessionsPathWidth  = 28;
        constexpr int kSessionsPanelWidth = 72;

    } // namespace

    void app::open_sessions() {
        dismiss_completions();
        refresh_sessions();
        overlay_ = overlay::sessions;
        list_    = {};
        if (!sessions_.empty()) {
            preview_session(sessions_.front().id);
        }
    }

    void app::build_sessions(screen& target, int width, int height) {
        overlay_labels_.clear();
        overlay_hints_.clear();
        overlay_labels_.reserve(sessions_.size());
        overlay_hints_.reserve(sessions_.size());
        for (auto const& item : sessions_) {
            std::string title = item.title;
            if (title.empty()) {
                title = item.id.empty() ? std::string("(untitled)") : item.id.substr(0, kShortIdLength);
            }
            std::string hint = detail::relative_time(item.updated);
            if (!item.cwd.empty()) {
                hint += " · " + fs::short_path(item.cwd, kSessionsPathWidth);
            }
            overlay_labels_.push_back(std::move(title));
            overlay_hints_.push_back(std::move(hint));
        }
        overlay_rows_.clear();
        overlay_rows_.reserve(overlay_labels_.size());
        for (std::size_t index = 0; index < overlay_labels_.size(); ++index) {
            overlay_rows_.emplace_back(overlay_labels_.at(index), overlay_hints_.at(index));
        }

        detail::list_overlay options;
        options.title       = "Sessions";
        options.footer      = "Enter load · r rename · n new · Esc close";
        options.empty_label = "(no saved sessions)";
        options.rows        = overlay_rows_;
        options.lines       = &overlay_lines_;
        options.state       = &list_;
        options.panel_width = kSessionsPanelWidth;
        (void) detail::paint_list_overlay(target, width, height, options, theme_);
    }

    bool app::handle_sessions_key(key_event const& event) {
        int const count = static_cast<int>(sessions_.size());
        if (detail::list_navigate(event, count, list_, detail::list_selection::single)) {
            if (!sessions_.empty() && list_.index >= 0 && list_.index < count) {
                preview_session(sessions_.at(static_cast<std::size_t>(list_.index)).id);
            }
            return true;
        }
        if (event.kind == key_kind::character && event.ch == U'n') {
            overlay_ = overlay::none;
            clear_preview();
            new_session();
            return true;
        }
        if (event.kind == key_kind::character && event.ch == U'r') {
            if (!busy_ && list_.index >= 0 && std::cmp_less(list_.index, sessions_.size())) {
                auto const identifier = sessions_.at(static_cast<std::size_t>(list_.index)).id;
                overlay_              = overlay::none;
                clear_preview();
                load_session(identifier);
                open_rename();
            }
            return true;
        }
        if (event.kind == key_kind::enter) {
            if (list_.index >= 0 && std::cmp_less(list_.index, sessions_.size())) {
                auto const identifier = sessions_.at(static_cast<std::size_t>(list_.index)).id;
                overlay_              = overlay::none;
                clear_preview();
                load_session(identifier);
            }
            return true;
        }
        return true;
    }

} // namespace dana::tui
