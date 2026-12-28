#include "../../types.hpp"
#include "../../ui/element.hpp"
#include "../app.hpp"
#include "../detail/formatting.hpp"
#include "helpers.hpp"

#include <algorithm>

namespace dana::tui {

    namespace {

        constexpr int kThemesContentWidth = 64;

        constexpr int kThemesPanelWidth = 72;

        constexpr int kThemesPanelHeight = 20;

    } // namespace

    void app::open_themes() {
        dismiss_completions();
        theme_before_overlay_ = theme_name_;
        auto const& themes    = all_themes();
        overlay_index_        = 0;
        for (std::size_t index = 0; index < themes.size(); ++index) {
            if (themes.at(index).name == theme_name_) {
                overlay_index_ = static_cast<int>(index);
                break;
            }
        }
        overlay_ = overlay::themes;
    }

    void app::build_themes(screen& target, int width, int height) {
        std::vector<std::pair<std::string, std::string>> rows;
        auto const&                                      themes = all_themes();
        rows.reserve(themes.size());
        for (auto const& theme_item : themes) {
            std::string hint(theme_item.description);
            if (theme_item.name == theme_name_) {
                hint += " · current";
            }
            rows.emplace_back(std::string(theme_item.name), std::move(hint));
        }

        element content = box(
          direction::vertical,
          {
            text(detail::list_lines(rows,
                                    overlay_index_,
                                    theme_.panel_style(),
                                    theme_.base().with_bg(theme_.selection),
                                    kThemesContentWidth),
                 0,
                 1),
            text({detail::make_line("Enter select · ↑/↓ preview · Esc cancel", theme_.dim().with_bg(theme_.panel))},
                 1,
                 0),
          },
          0,
          1);
        content.pad_x = 1;
        content.pad_y = 1;

        element panel = box(direction::vertical, {std::move(content)}, 0, 1);
        panel.border  = true;
        panel.title   = "Theme";
        panel.st      = theme_.panel_style();
        layout(panel, detail::centered(width, height, kThemesPanelWidth, kThemesPanelHeight));
        paint(panel, target);
    }

    bool app::handle_themes_key(key_event const& event) {
        auto const& themes = all_themes();
        auto const  count  = static_cast<int>(themes.size());
        if (event.kind == key_kind::up) {
            overlay_index_ = std::max(0, overlay_index_ - 1);
            if (overlay_index_ < count) {
                apply_theme(themes.at(static_cast<std::size_t>(overlay_index_)).name, false);
            }
            return true;
        }
        if (event.kind == key_kind::down) {
            overlay_index_ = std::min(count - 1, overlay_index_ + 1);
            if (overlay_index_ >= 0 && overlay_index_ < count) {
                apply_theme(themes.at(static_cast<std::size_t>(overlay_index_)).name, false);
            }
            return true;
        }
        if (event.kind == key_kind::enter) {
            if (overlay_index_ >= 0 && overlay_index_ < count) {
                apply_theme(themes.at(static_cast<std::size_t>(overlay_index_)).name, true);
                status_ = "theme: " + theme_name_;
            }
            overlay_ = overlay::none;
            return true;
        }
        return true;
    }

} // namespace dana::tui
