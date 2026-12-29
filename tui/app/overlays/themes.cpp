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

        constexpr int kThemesPanelWidth = 72;

    } // namespace

    void app::open_themes() {
        dismiss_completions();
        theme_before_overlay_ = theme_name_;
        auto const& themes    = all_themes();
        list_                 = {};
        for (std::size_t index = 0; index < themes.size(); ++index) {
            if (themes.at(index).name == theme_name_) {
                list_.index = static_cast<int>(index);
                break;
            }
        }
        overlay_ = overlay::themes;
    }

    void app::build_themes(screen& target, int width, int height) {
        auto const& themes = all_themes();
        overlay_labels_.clear();
        overlay_hints_.clear();
        overlay_labels_.reserve(themes.size());
        overlay_hints_.reserve(themes.size());
        for (auto const& theme_item : themes) {
            std::string hint(theme_item.description);
            if (theme_item.name == theme_name_) {
                hint += " · current";
            }
            overlay_labels_.emplace_back(theme_item.name);
            overlay_hints_.push_back(std::move(hint));
        }
        overlay_rows_.clear();
        overlay_rows_.reserve(overlay_labels_.size());
        for (std::size_t index = 0; index < overlay_labels_.size(); ++index) {
            overlay_rows_.emplace_back(overlay_labels_.at(index), overlay_hints_.at(index));
        }

        detail::list_overlay options;
        options.title       = "Theme";
        options.footer      = "Enter select · ↑/↓ preview · Esc cancel";
        options.rows        = overlay_rows_;
        options.lines       = &overlay_lines_;
        options.state       = &list_;
        options.panel_width = kThemesPanelWidth;
        (void) detail::paint_list_overlay(target, width, height, options, theme_);
    }

    bool app::handle_themes_key(key_event const& event) {
        auto const& themes = all_themes();
        int const   count  = static_cast<int>(themes.size());
        int const   before = list_.index;
        if (detail::list_navigate(event, count, list_, detail::list_selection::single)) {
            if (list_.index != before && list_.index >= 0 && list_.index < count) {
                apply_theme(themes.at(static_cast<std::size_t>(list_.index)).name, false);
            }
            return true;
        }
        if (event.kind == key_kind::enter) {
            if (list_.index >= 0 && list_.index < count) {
                apply_theme(themes.at(static_cast<std::size_t>(list_.index)).name, true);
                status_ = "theme: " + theme_name_;
            }
            overlay_ = overlay::none;
            return true;
        }
        return true;
    }

} // namespace dana::tui
