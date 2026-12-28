#include "../app.hpp"
#include "../detail/chain.hpp"
#include "../detail/formatting.hpp"

namespace dana::tui {

    std::vector<styled_line> app::header_lines(int width) {
        std::vector<styled_line> out;
        tab_hits_.clear();
        tab_bar_y_  = -1;
        plus_begin_ = -1;
        plus_end_   = -1;
        if (tabs_.empty()) {
            tab_first_ = 0;
            return out;
        }

        struct tab_item {
            int         index = 0;
            std::string label;
            int         width = 0;
        };

        std::vector<tab_item> items;
        items.reserve(tabs_.size());
        int const label_cap = std::clamp(width / 4, 6, 24);
        for (std::size_t i = 0; i < tabs_.size(); ++i) {
            tab const&  value = tabs_.at(i);
            std::string label = tab_title(value);
            if (std::cmp_equal(i, active_tab_)) {
                // The active tab's snapshot may lag behind the live view.
                tab live        = value;
                live.transcript = transcript_;
                label           = tab_title(live);
            }
            label                = detail::clip_to_width(label, label_cap);
            // " label  " or " label ×": leading space, label, a space, and the
            // close slot (hidden until the tab is hovered).
            int const item_width = visible_width(label) + 3;
            items.push_back({.index = static_cast<int>(i), .label = std::move(label), .width = item_width});
        }

        int const last_index = static_cast<int>(items.size()) - 1;
        int const active     = std::clamp(active_tab_, 0, last_index);
        tab_first_           = std::clamp(tab_first_, 0, last_index);

        // Reserve room for the overflow arrows and the trailing `+` button.
        int const  plus_width = 2;
        auto const fits       = [&](int first, int last) {
            int used = (first > 0 ? 2 : 0) + (last < last_index ? 2 : 0) + plus_width;
            for (int i = first; i <= last; ++i) {
                used += items.at(static_cast<std::size_t>(i)).width;
            }
            return used <= width;
        };

        int first = std::min(tab_first_, active);
        int last  = first;
        while (last < last_index && fits(first, last + 1)) {
            ++last;
        }
        while (active > last) {
            ++first;
            last = first;
            while (last < last_index && fits(first, last + 1)) {
                ++last;
            }
        }
        // A very narrow terminal still gets one tab: shrink its label.
        if (!fits(first, first)) {
            int const arrows = (first > 0 ? 2 : 0) + (first < last_index ? 2 : 0);
            int const room   = std::max(4, width - arrows - plus_width);
            auto&     item   = items.at(static_cast<std::size_t>(first));
            item.label       = detail::clip_to_width(item.label, std::max(1, room - 3));
            item.width       = visible_width(item.label) + 3;
        }
        tab_first_ = first;

        int const   bar_row = static_cast<int>(out.size());
        style const dim     = theme_.dim().with_bg(theme_.panel);
        styled_line bar;
        int         pos_x = 0;
        if (first > 0) {
            bar.append("‹ ", dim);
            pos_x += 2;
        }
        for (int i = first; i <= last; ++i) {
            auto const& item          = items.at(static_cast<std::size_t>(i));
            bool const  is_active     = i == active_tab_;
            int const   begin         = pos_x;
            int const   close_begin   = begin + 1 + visible_width(item.label) + 1;
            int const   close_end     = close_begin + 1;
            int const   end           = close_end;
            bool const  hovered       = mouse_y_ == bar_row && mouse_x_ >= begin && mouse_x_ < end;
            bool const  close_hovered = hovered && mouse_x_ >= close_begin && mouse_x_ < close_end;
            color const tab_bg        = is_active ? theme_.surface : theme_.panel;
            style       text_style    = is_active ? theme_.accent_style().with_bg(tab_bg) : dim;
            if (!is_active && hovered) {
                text_style = theme_.base().with_fg(theme_.fg).with_bg(tab_bg);
            }
            bar.append(" " + item.label + " ", text_style);
            style close_style = text_style;
            if (hovered) {
                close_style = theme_.base().with_fg(theme_.error).with_bg(tab_bg);
                if (close_hovered) {
                    close_style = close_style.with_attrs(attr_bold);
                }
            }
            bar.append(hovered ? "×" : " ", close_style);
            pos_x = end;
            tab_hits_.push_back({
              .index       = item.index,
              .begin       = begin,
              .end         = end,
              .close_begin = close_begin,
              .close_end   = close_end,
            });
        }
        if (last < last_index) {
            bar.append(" ›", dim);
            pos_x += 2;
        }
        plus_begin_             = pos_x;
        bool const plus_hovered = mouse_y_ == bar_row && mouse_x_ >= pos_x && mouse_x_ < pos_x + plus_width;
        bar.append(" ", dim);
        bar.append("+",
                   plus_hovered ? theme_.accent_style().with_bg(theme_.surface).with_attrs(attr_bold)
                                : theme_.accent_style().with_bg(theme_.panel));
        pos_x     += plus_width;
        plus_end_  = pos_x;
        out.push_back(std::move(bar));
        tab_bar_y_ = bar_row;
        return out;
    }

} // namespace dana::tui
