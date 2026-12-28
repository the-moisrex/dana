#include "../../ui/element.hpp"
#include "../app.hpp"
#include "../detail/formatting.hpp"
#include "../overlays/helpers.hpp"
#include "layout.hpp"

namespace dana::tui {

    void app::build_completions(screen& target, int width, int height, int composer_y) {
        if (completions_.empty()) {
            return;
        }

        int const max_rows  = 8;
        int const count     = std::min<int>(static_cast<int>(completions_.size()), max_rows);
        int const panel_h   = count + 2;
        int const panel_w   = std::max(1, width - 2);
        int const content_w = std::max(1, panel_w - 2);

        // Keep the selected row visible when the list is scrolled.
        int offset = 0;
        if (completion_index_ >= count) {
            offset = completion_index_ - count + 1;
        }

        std::vector<std::pair<std::string, std::string>> rows;
        rows.reserve(static_cast<std::size_t>(count));
        for (int i = 0; i < count; ++i) {
            auto const& item = completions_.at(static_cast<std::size_t>(offset) + static_cast<std::size_t>(i));
            rows.emplace_back(item.label, item.detail);
        }

        element content = text(
          detail::list_lines(rows,
                             completion_index_ - offset,
                             theme_.panel_style(),
                             theme_.base().with_bg(theme_.selection),
                             content_w),
          0,
          1);

        element panel = box(direction::vertical, {std::move(content)}, panel_h, 0);
        panel.border  = true;
        panel.title   = completion_title_;
        panel.st      = theme_.panel_style();

        int pos_y = composer_y - panel_h;
        if (pos_y < 1) {
            pos_y = std::min(composer_y + 1, std::max(0, height - panel_h));
        }
        layout(panel, rect{.x = 1, .y = pos_y, .w = panel_w, .h = panel_h});
        paint(panel, target);
    }

} // namespace dana::tui
