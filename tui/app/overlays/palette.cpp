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

        constexpr int kPalettePanelWidth = 72;

    } // namespace

    void app::open_palette() {
        dismiss_completions();
        overlay_ = overlay::palette;
        palette_query_.clear();
        list_ = {};
    }

    void app::build_palette(screen& target, int width, int height) {
        auto const items = filtered_commands();
        overlay_rows_.clear();
        overlay_rows_.reserve(items.size());
        for (auto const& item : items) {
            overlay_rows_.emplace_back(item.label, item.hint);
        }

        std::string title = "Commands · " + std::to_string(items.size());
        if (std::cmp_not_equal(items.size(), commands_.size())) {
            title += " of " + std::to_string(commands_.size());
        }

        detail::list_overlay options;
        options.title             = title;
        options.footer            = "↑↓ move · Enter run · Esc close";
        options.empty_label       = "(no matching commands)";
        options.query             = palette_query_;
        options.query_placeholder = "type to filter";
        options.rows              = overlay_rows_;
        options.lines             = &overlay_lines_;
        options.state             = &list_;
        options.panel_width       = kPalettePanelWidth;
        options.has_query         = true;
        (void) detail::paint_list_overlay(target, width, height, options, theme_);
    }

    bool app::handle_palette_key(key_event const& event) {
        auto const items = filtered_commands();
        int const  count = static_cast<int>(items.size());
        if (detail::list_navigate(event, count, list_, detail::list_selection::single)) {
            return true;
        }
        if (event.kind == key_kind::enter) {
            if (!items.empty() && list_.index >= 0 && list_.index < count) {
                auto const action = items.at(static_cast<std::size_t>(list_.index)).action;
                overlay_          = overlay::none;
                if (action) {
                    action();
                }
            }
            return true;
        }
        if (event.kind == key_kind::backspace) {
            if (!palette_query_.empty()) {
                palette_query_.pop_back();
                list_.index  = 0;
                list_.scroll = 0;
            }
            return true;
        }
        if (event.kind == key_kind::character && event.mods == 0) {
            palette_query_ += encode_utf8(event.ch);
            list_.index     = 0;
            list_.scroll    = 0;
            return true;
        }
        return true;
    }

} // namespace dana::tui
