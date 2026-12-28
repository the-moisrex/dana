#include "../../../core/fs.hpp"
#include "../../types.hpp"
#include "../../ui/element.hpp"
#include "../app.hpp"
#include "../detail/formatting.hpp"
#include "helpers.hpp"

#include <algorithm>

namespace dana::tui {

    namespace {

        constexpr std::size_t kShortIdLength = 12;

        constexpr int kSessionsContentWidth = 64;

        constexpr int kSessionsPathWidth = 28;

        constexpr int kSessionsPanelWidth = 72;

        constexpr int kSessionsPanelHeight = 20;

    } // namespace

    void app::open_sessions() {
        dismiss_completions();
        refresh_sessions();
        overlay_       = overlay::sessions;
        overlay_index_ = 0;
        if (!sessions_.empty()) {
            preview_session(sessions_.front().id);
        }
    }

    void app::build_sessions(screen& target, int width, int height) {
        std::vector<std::pair<std::string, std::string>> rows;
        rows.reserve(sessions_.size());
        for (auto const& item : sessions_) {
            std::string title = item.title;
            if (title.empty()) {
                title = item.id.empty() ? std::string("(untitled)") : item.id.substr(0, kShortIdLength);
            }
            std::string hint = detail::relative_time(item.updated);
            if (!item.cwd.empty()) {
                hint += " · " + fs::short_path(item.cwd, kSessionsPathWidth);
            }
            rows.emplace_back(std::move(title), std::move(hint));
        }
        if (rows.empty()) {
            rows.emplace_back("(no saved sessions)", "");
        }

        element content = box(
          direction::vertical,
          {
            text(detail::list_lines(rows,
                                    overlay_index_,
                                    theme_.panel_style(),
                                    theme_.base().with_bg(theme_.selection),
                                    kSessionsContentWidth),
                 0,
                 1),
            text({detail::make_line("Enter load · r rename · n new · Esc close", theme_.dim().with_bg(theme_.panel))},
                 1,
                 0),
          },
          0,
          1);
        content.pad_x = 1;
        content.pad_y = 1;

        element panel = box(direction::vertical, {std::move(content)}, 0, 1);
        panel.border  = true;
        panel.title   = "Sessions";
        panel.st      = theme_.panel_style();
        layout(panel, detail::centered(width, height, kSessionsPanelWidth, kSessionsPanelHeight));
        paint(panel, target);
    }

    bool app::handle_sessions_key(key_event const& event) {
        if (event.kind == key_kind::up) {
            overlay_index_ = std::max(0, overlay_index_ - 1);
            if (!sessions_.empty()) {
                preview_session(sessions_.at(static_cast<std::size_t>(overlay_index_)).id);
            }
            return true;
        }
        if (event.kind == key_kind::down) {
            overlay_index_ = std::min(std::max(0, static_cast<int>(sessions_.size()) - 1), overlay_index_ + 1);
            if (!sessions_.empty()) {
                preview_session(sessions_.at(static_cast<std::size_t>(overlay_index_)).id);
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
            if (!busy_ && overlay_index_ >= 0 && std::cmp_less(overlay_index_, sessions_.size())) {
                auto const identifier = sessions_.at(static_cast<std::size_t>(overlay_index_)).id;
                overlay_              = overlay::none;
                clear_preview();
                load_session(identifier);
                open_rename();
            }
            return true;
        }
        if (event.kind == key_kind::enter) {
            if (overlay_index_ >= 0 && std::cmp_less(overlay_index_, sessions_.size())) {
                auto const identifier = sessions_.at(static_cast<std::size_t>(overlay_index_)).id;
                overlay_              = overlay::none;
                clear_preview();
                load_session(identifier);
            }
            return true;
        }
        return true;
    }

} // namespace dana::tui
