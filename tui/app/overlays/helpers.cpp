

#include "helpers.hpp"

#include "../../text.hpp"
#include "../../types.hpp"
#include "../detail/formatting.hpp"

#include <algorithm>
#include <cstddef>
#include <string>
#include <utility>
#include <vector>

namespace dana::tui::detail {

    rect centered(int width, int height, int panel_width, int panel_height) {
        int const box_width  = std::min(panel_width, std::max(1, width - 4));
        int const box_height = std::min(panel_height, std::max(1, height - 4));
        return rect{.x = (width - box_width) / 2, .y = (height - box_height) / 2, .w = box_width, .h = box_height};
    }

    std::vector<styled_line> list_lines(
      std::vector<std::pair<std::string, std::string>> const& items,
      int                                                     selected,
      style const&                                            base,
      style const&                                            highlight,
      int                                                     width) {
        int label_col = 0;
        for (auto const& item : items) {
            label_col = std::max(label_col, visible_width(item.first));
        }
        label_col = std::min(label_col, std::max(4, width / 2));

        std::vector<styled_line> lines;
        for (std::size_t index = 0; index < items.size(); ++index) {
            std::string const label   = clip_to_width(items.at(index).first, label_col);
            int const         label_w = visible_width(label);
            int const         gap     = std::max(2, label_col - label_w + 2);
            int const         room    = std::max(0, width - 1 - label_w - gap);
            std::string const hint    = clip_to_width(items.at(index).second, room);

            std::string line;
            line += ' ';
            line += label;
            line.append(static_cast<std::size_t>(gap), ' ');
            line           += hint;
            int const used  = visible_width(line);
            if (used < width) {
                line.append(static_cast<std::size_t>(width - used), ' ');
            }

            style const text_style = std::cmp_equal(index, selected) ? highlight : base;
            styled_line out;
            out.append(line, text_style);
            lines.push_back(std::move(out));
        }
        return lines;
    }

} // namespace dana::tui::detail
