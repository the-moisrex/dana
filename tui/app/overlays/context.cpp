#include "../../types.hpp"
#include "../../ui/element.hpp"
#include "../app.hpp"
#include "../detail/formatting.hpp"
#include "helpers.hpp"

#include <algorithm>
#include <format>

namespace dana::tui {

    int app::context_turn() const {
        if (context_entry_ < 0 || std::cmp_greater_equal(context_entry_, transcript_.size())) {
            return -1;
        }
        return transcript_.at(static_cast<std::size_t>(context_entry_)).turn;
    }

    std::vector<std::pair<std::string, bool>> app::context_items() const {
        int const  turn     = context_turn();
        bool const has_turn = turn >= 0;
        return {
          {"Copy selection", has_selection_},
          {"Copy all", !last_transcript_.empty()},
          {"Clear selection", has_selection_},
          {"Expand/Collapse", context_fold_ >= 0},
          {has_turn ? std::format("Revert to turn {}", turn + 1) : "Revert to turn", has_turn},
          {has_turn ? std::format("Fork from turn {}", turn + 1) : "Fork from turn", has_turn && turn > 0},
        };
    }

    void app::open_context_menu(int pos_x, int pos_y) {
        // A right-click ends any in-progress drag but keeps its highlight.
        selecting_       = false;
        overlay_         = overlay::context_menu;
        context_x_       = pos_x;
        context_y_       = pos_y;
        context_fold_    = fold_target_at(pos_y);
        context_entry_   = entry_target_at(pos_y);
        auto const items = context_items();
        overlay_index_   = 0;
        while (
          std::cmp_less(overlay_index_, items.size()) && !items.at(static_cast<std::size_t>(overlay_index_)).second)
        {
            ++overlay_index_;
        }
        if (std::cmp_greater_equal(overlay_index_, items.size())) {
            overlay_index_ = 0;
        }
    }

    void app::activate_context_item() {
        auto const items = context_items();
        if (overlay_index_ < 0 || std::cmp_greater_equal(overlay_index_, items.size())) {
            return;
        }
        if (!items.at(static_cast<std::size_t>(overlay_index_)).second) {
            return;
        }
        switch (overlay_index_) {
            case 0: copy_selection(); break;
            case 1: copy_all(); break;
            case 2: clear_selection(); break;
            case 3:
                if (context_fold_ >= 0) {
                    toggle_entry(static_cast<std::size_t>(context_fold_));
                }
                break;
            case 4: {
                int const turn = context_turn();
                if (turn >= 0) {
                    perform_revert(static_cast<std::size_t>(turn));
                }
                break;
            }
            case 5: {
                int const turn = context_turn();
                if (turn > 0) {
                    perform_fork(static_cast<std::size_t>(turn));
                }
                break;
            }
            default: break;
        }
        overlay_ = overlay::none;
    }

    void app::build_context(screen& target, int width, int height) {
        auto const items      = context_items();
        int const  box_width  = std::min(24, std::max(1, width));
        int const  box_height = static_cast<int>(items.size()) + 2;

        int const pos_x = std::clamp(context_x_, 0, std::max(0, width - box_width));
        int       pos_y = context_y_;
        if (pos_y + box_height > height) {
            pos_y = context_y_ - box_height;
        }
        pos_y = std::clamp(pos_y, 0, std::max(0, height - box_height));

        // Remember the painted rectangle so a click can be mapped to its rows.
        context_x_ = pos_x;
        context_y_ = pos_y;
        context_w_ = box_width;
        context_h_ = box_height;

        int const                content_w = std::max(1, box_width - 2);
        std::vector<styled_line> lines;
        for (std::size_t index = 0; index < items.size(); ++index) {
            style text_style = theme_.panel_style();
            if (!items.at(index).second) {
                text_style = theme_.dim().with_bg(theme_.panel);
            } else if (std::cmp_equal(index, overlay_index_)) {
                text_style = theme_.base().with_bg(theme_.selection);
            }

            std::string label = " " + items.at(index).first;
            int const   used  = visible_width(label);
            if (used < content_w) {
                label.append(static_cast<std::size_t>(content_w - used), ' ');
            }
            styled_line line;
            line.append(label, text_style);
            lines.push_back(std::move(line));
        }

        element content = text(std::move(lines), 0, 1);
        element panel   = box(direction::vertical, {std::move(content)}, 0, 1);
        panel.border    = true;
        panel.title     = "Selection";
        panel.st        = theme_.panel_style();
        layout(panel, rect{.x = pos_x, .y = pos_y, .w = box_width, .h = box_height});
        paint(panel, target);
    }

    bool app::handle_context_key(key_event const& event) {
        if (event.kind == key_kind::mouse) {
            auto const& mouse = event.mouse;
            if (!mouse.press) {
                return true;
            }
            if (mouse.button == 2) {
                overlay_ = overlay::none;
                return true;
            }
            if (mouse.button == 0) {
                bool const inside = mouse.x >= context_x_ && mouse.x < context_x_ + context_w_ &&
                                    mouse.y >= context_y_ && mouse.y < context_y_ + context_h_;
                if (inside) {
                    int const row = mouse.y - context_y_ - 1;
                    if (row >= 0 && std::cmp_less(row, context_items().size())) {
                        overlay_index_ = row;
                        activate_context_item();
                    }
                } else {
                    overlay_ = overlay::none;
                }
            }
            return true;
        }
        int const count = static_cast<int>(context_items().size());
        if (event.kind == key_kind::up) {
            overlay_index_ = std::max(0, overlay_index_ - 1);
            return true;
        }
        if (event.kind == key_kind::down) {
            overlay_index_ = std::min(std::max(0, count - 1), overlay_index_ + 1);
            return true;
        }
        if (event.kind == key_kind::enter) {
            activate_context_item();
            return true;
        }
        return true;
    }

} // namespace dana::tui
