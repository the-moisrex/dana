#include "../../types.hpp"
#include "../app.hpp"
#include "../detail/formatting.hpp"
#include "helpers.hpp"
#include "list.hpp"

#include <algorithm>
#include <cstddef>
#include <format>
#include <string>

namespace dana::tui {

    namespace {

        constexpr int kContextPanelWidth    = 24;
        constexpr int kContextRowOffset     = 2; // border (1) + vertical padding (1)
        constexpr int kContextCopySelection = 0;
        constexpr int kContextCopyAll       = 1;
        constexpr int kContextClear         = 2;
        constexpr int kContextToggleFold    = 3;
        constexpr int kContextRevert        = 4;
        constexpr int kContextFork          = 5;

    } // namespace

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
        list_            = {};
        while (std::cmp_less(list_.index, items.size()) && !items.at(static_cast<std::size_t>(list_.index)).second) {
            ++list_.index;
        }
        if (std::cmp_greater_equal(list_.index, items.size())) {
            list_.index = 0;
        }
    }

    void app::activate_context_item() {
        auto const items = context_items();
        if (list_.index < 0 || std::cmp_greater_equal(list_.index, items.size())) {
            return;
        }
        if (!items.at(static_cast<std::size_t>(list_.index)).second) {
            return;
        }
        switch (list_.index) {
            case kContextCopySelection: copy_selection(); break;
            case kContextCopyAll: copy_all(); break;
            case kContextClear: clear_selection(); break;
            case kContextToggleFold:
                if (context_fold_ >= 0) {
                    toggle_entry(static_cast<std::size_t>(context_fold_));
                }
                break;
            case kContextRevert: {
                int const turn = context_turn();
                if (turn >= 0) {
                    perform_revert(static_cast<std::size_t>(turn));
                }
                break;
            }
            case kContextFork: {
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
        auto const items = context_items();
        overlay_rows_.clear();
        overlay_rows_.reserve(items.size());
        for (auto const& item : items) {
            overlay_rows_.emplace_back(item.first, std::string_view{}, item.second);
        }

        detail::list_overlay options;
        options.title       = "Selection";
        options.rows        = overlay_rows_;
        options.lines       = &overlay_lines_;
        options.state       = &list_;
        options.panel_width = kContextPanelWidth;
        options.anchor_x    = context_x_;
        options.anchor_y    = context_y_;
        options.placement   = detail::list_placement::anchored;
        options.show_footer = false;
        options.show_marker = false;
        rect const area     = detail::paint_list_overlay(target, width, height, options, theme_);
        context_x_          = area.x;
        context_y_          = area.y;
        context_w_          = area.w;
        context_h_          = area.h;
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
                    int const row = mouse.y - context_y_ - kContextRowOffset;
                    if (row >= 0 && std::cmp_less(row, context_items().size())) {
                        list_.index = row;
                        activate_context_item();
                    }
                } else {
                    overlay_ = overlay::none;
                }
            }
            return true;
        }
        int const count = static_cast<int>(context_items().size());
        if (detail::list_navigate(event, count, list_, detail::list_selection::single)) {
            return true;
        }
        if (event.kind == key_kind::enter) {
            activate_context_item();
            return true;
        }
        return true;
    }

} // namespace dana::tui
