#include "../../types.hpp"
#include "../../ui/element.hpp"
#include "../app.hpp"
#include "../detail/formatting.hpp"
#include "helpers.hpp"

#include <algorithm>

namespace dana::tui {

    namespace {

        constexpr int kPalettePanelHeight = 18;

    } // namespace

    void app::open_palette() {
        dismiss_completions();
        overlay_ = overlay::palette;
        palette_query_.clear();
        palette_index_ = 0;
    }

    void app::build_palette(screen& target, int width, int height) {
        auto const                                       items = filtered_commands();
        std::vector<std::pair<std::string, std::string>> rows;
        rows.reserve(items.size());
        for (auto const& item : items) {
            rows.emplace_back(item.label, item.hint);
        }

        int const   panel_w = std::min(70, width - 4);
        styled_line query;
        query.append("> ", theme_.accent_style().with_bg(theme_.panel));
        query.append(palette_query_.empty() ? "type to filter" : palette_query_,
                     palette_query_.empty() ? theme_.dim().with_bg(theme_.panel) : theme_.base().with_bg(theme_.panel));

        element content = box(
          direction::vertical,
          {
            text({query}, 1, 0),
            text(detail::list_lines(rows,
                                    palette_index_,
                                    theme_.panel_style(),
                                    theme_.base().with_bg(theme_.selection),
                                    panel_w - 4),
                 0,
                 1),
          },
          0,
          1);
        content.pad_x = 1;
        content.pad_y = 1;

        element panel = box(direction::vertical, {std::move(content)}, 0, 1);
        panel.border  = true;
        panel.title   = "Commands";
        panel.st      = theme_.panel_style();
        layout(panel, detail::centered(width, height, panel_w, kPalettePanelHeight));
        paint(panel, target);
    }

    bool app::handle_palette_key(key_event const& event) {
        if (event.kind == key_kind::up) {
            palette_index_ = std::max(0, palette_index_ - 1);
            return true;
        }
        if (event.kind == key_kind::down) {
            palette_index_ += 1;
            return true;
        }
        if (event.kind == key_kind::enter) {
            auto const items = filtered_commands();
            if (!items.empty() && palette_index_ >= 0 && std::cmp_less(palette_index_, items.size())) {
                auto const action = items.at(static_cast<std::size_t>(palette_index_)).action;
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
                palette_index_ = 0;
            }
            return true;
        }
        if (event.kind == key_kind::character && event.mods == 0) {
            palette_query_ += encode_utf8(event.ch);
            palette_index_  = 0;
            return true;
        }
        return true;
    }

} // namespace dana::tui
