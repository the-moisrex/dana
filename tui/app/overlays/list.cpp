#include "list.hpp"

#include "../../ui/element.hpp"
#include "../detail/formatting.hpp"
#include "helpers.hpp"

#include <algorithm>
#include <cstddef>
#include <string>

namespace dana::tui::detail {

    namespace {

        constexpr int kChromeRows   = 4; // border (2) + vertical padding (2)
        constexpr int kQueryRows    = 1;
        constexpr int kFooterRows   = 1;
        constexpr int kMinWidth     = 1;
        constexpr int kMinLabelCol  = 4;
        constexpr int kMarkerCols   = 2;
        constexpr int kNoMarkerCols = 1;
        constexpr int kWheelStep    = 3;

        // Append `text` clipped to `columns` display columns, returning the
        // width actually appended. Avoids an intermediate string when it fits.
        int append_clipped(styled_line& out, std::string_view text, int columns, style const& text_style) {
            if (columns <= 0) {
                return 0;
            }
            int const width = visible_width(text);
            if (width <= columns) {
                out.append(text, text_style);
                return width;
            }
            std::string clipped;
            int         used = 0;
            for (char32_t const codepoint : decode_utf8(text)) {
                int const cell_width = codepoint_width(codepoint);
                if (used + cell_width > columns - 1) {
                    break;
                }
                clipped += encode_utf8(codepoint);
                used    += cell_width;
            }
            clipped += "…";
            out.append(clipped, text_style);
            return used + 1;
        }

        void append_spaces(styled_line& out, int count, style const& text_style) {
            if (count > 0) {
                out.append(std::string(static_cast<std::size_t>(count), ' '), text_style);
            }
        }

        void paint_panel_rect(
          screen&          target,
          rect const&      area,
          std::string_view title,
          theme const&     theme,
          element          content) {
            element panel = box(direction::vertical, {std::move(content)}, 0, 1);
            panel.border  = true;
            panel.title   = std::string(title);
            panel.st      = theme.panel_style();
            layout(panel, area);
            paint(panel, target);
        }

        rect anchored_rect(int width, int height, int panel_width, int panel_height, int anchor_x, int anchor_y) {
            int const box_width  = std::min(panel_width, std::max(kMinWidth, width));
            int const box_height = std::min(panel_height, std::max(kMinWidth, height));
            int const pos_x      = std::clamp(anchor_x, 0, std::max(0, width - box_width));
            int       pos_y      = anchor_y;
            if (pos_y + box_height > height) {
                pos_y = anchor_y - box_height;
            }
            pos_y = std::clamp(pos_y, 0, std::max(0, height - box_height));
            return rect{.x = pos_x, .y = pos_y, .w = box_width, .h = box_height};
        }

        styled_line make_query_line(std::string_view query, std::string_view placeholder, theme const& theme) {
            styled_line line;
            line.append("> ", theme.accent_style().with_bg(theme.panel));
            if (query.empty()) {
                line.append(placeholder, theme.dim().with_bg(theme.panel));
            } else {
                line.append(query, theme.base().with_bg(theme.panel));
            }
            return line;
        }

        styled_line make_footer_line(
          int              content_width,
          int              start,
          int              visible,
          int              total,
          std::string_view footer,
          theme const&     theme) {
            style const dim_style   = theme.dim().with_bg(theme.panel);
            style const count_style = theme.accent_style().with_bg(theme.panel);
            std::string right;
            if (total > visible) {
                right = std::to_string(start + 1) + "–" + std::to_string(std::min(total, start + visible)) + " of " +
                        std::to_string(total);
            }
            int const right_width = visible_width(right);
            int const left_room   = std::max(0, content_width - right_width - (right_width > 0 ? 2 : 0));

            styled_line line;
            int const   left_width = append_clipped(line, footer, left_room, dim_style);
            int const   gap        = std::max(0, content_width - left_width - right_width);
            append_spaces(line, gap, dim_style);
            line.append(right, count_style);
            return line;
        }

    } // namespace

    rect paint_panel(
      screen&          target,
      int              width,
      int              height,
      int              panel_width,
      int              panel_height,
      std::string_view title,
      theme const&     theme,
      element          content) {
        rect const area = centered(width, height, panel_width, panel_height);
        paint_panel_rect(target, area, title, theme, std::move(content));
        return area;
    }

    bool list_navigate(key_event const& event, int count, list_state& state, list_selection selection) {
        int amount = 0;
        if (event.kind == key_kind::up) {
            amount = -1;
        } else if (event.kind == key_kind::down) {
            amount = 1;
        } else if (event.kind == key_kind::page_up) {
            amount = -std::max(1, state.visible);
        } else if (event.kind == key_kind::page_down) {
            amount = std::max(1, state.visible);
        } else if (event.kind == key_kind::mouse && event.mouse.wheel) {
            amount = event.mouse.wheel_dir * kWheelStep;
        } else {
            return false;
        }

        if (selection == list_selection::none) {
            int const max_scroll = std::max(0, count - std::max(1, state.visible));
            state.scroll         = std::clamp(state.scroll + amount, 0, max_scroll);
            state.index          = state.scroll;
            return true;
        }
        state.index = std::clamp(state.index + amount, 0, std::max(0, count - 1));
        return true;
    }

    rect paint_list_overlay(screen& target, int width, int height, list_overlay const& options, theme const& theme) {
        int const  row_count = static_cast<int>(options.rows.size());
        bool const has_rows  = row_count > 0;
        int const  leading   = (options.has_query ? kQueryRows : 0) + static_cast<int>(options.header.size());
        int const  trailing  = static_cast<int>(options.trailing.size()) + (options.show_footer ? kFooterRows : 0);
        int const  desired_h = kChromeRows + leading + trailing + std::max(1, row_count);

        rect const area =
          options.placement == list_placement::anchored
            ? anchored_rect(width, height, options.panel_width, desired_h, options.anchor_x, options.anchor_y)
            : centered(width, height, options.panel_width, desired_h);

        int const visible  = std::max(1, area.h - kChromeRows - leading - trailing);
        int       start    = 0;
        int       selected = -1;
        if (options.state != nullptr) {
            options.state->visible = visible;
            if (options.selection == list_selection::single) {
                int const index      = has_rows ? std::clamp(options.state->index, 0, row_count - 1) : 0;
                options.state->index = index;
                int const max_scroll = std::max(0, row_count - visible);
                int       scroll     = std::clamp(options.state->scroll, 0, max_scroll);
                if (has_rows) {
                    if (index < scroll) {
                        scroll = index;
                    } else if (index >= scroll + visible) {
                        scroll = index - visible + 1;
                    }
                    scroll = std::clamp(scroll, 0, max_scroll);
                }
                options.state->scroll = scroll;
                start                 = scroll;
                selected              = has_rows ? index : -1;
            } else {
                int const max_scroll  = std::max(0, row_count - visible);
                options.state->scroll = std::clamp(options.state->scroll, 0, max_scroll);
                options.state->index  = options.state->scroll;
                start                 = options.state->scroll;
            }
        }

        int const content_width = std::max(kMinWidth, area.w - 4);
        int const gutter_width  = options.show_marker ? kMarkerCols : kNoMarkerCols;

        int  label_col = 0;
        bool any_hint  = false;
        for (auto const& row : options.rows) {
            label_col = std::max(label_col, visible_width(row.label));
            any_hint  = any_hint || !row.hint.empty();
        }
        int const max_label_col =
          any_hint ? std::max(kMinLabelCol, content_width / 2) : std::max(kMinLabelCol, content_width - gutter_width);
        label_col = std::min(label_col, max_label_col);

        std::vector<styled_line>  local_lines;
        std::vector<styled_line>& lines = options.lines != nullptr ? *options.lines : local_lines;
        lines.clear();
        lines.reserve(static_cast<std::size_t>(visible));

        style const panel_style = theme.panel_style();
        style const dim_style   = theme.dim().with_bg(theme.panel);
        style const sel_bg      = theme.base().with_bg(theme.selection);
        style const sel_marker  = theme.accent_style().with_bg(theme.selection);
        style const sel_label   = theme.accent_style().with_bg(theme.selection);
        style const sel_hint    = sel_bg;
        style const row_sel_bg  = sel_bg;

        if (!has_rows) {
            styled_line line;
            append_spaces(line, gutter_width, panel_style);
            int const used =
              gutter_width + append_clipped(line, options.empty_label, content_width - gutter_width, dim_style);
            append_spaces(line, content_width - used, panel_style);
            lines.push_back(std::move(line));
        } else {
            int const end = std::min(row_count, start + visible);
            for (int index = std::max(0, start); index < end; ++index) {
                auto const& row      = options.rows.at(static_cast<std::size_t>(index));
                bool const  is_sel   = index == selected && row.enabled;
                bool const  disabled = !row.enabled;
                style       marker   = panel_style;
                style       label    = panel_style;
                if (is_sel) {
                    marker = sel_marker;
                    label  = sel_label;
                } else if (disabled) {
                    marker = dim_style;
                    label  = dim_style;
                }
                style const hint   = is_sel ? sel_hint : dim_style;
                style const row_bg = is_sel ? row_sel_bg : panel_style;

                styled_line line;
                if (options.show_marker) {
                    line.append(is_sel ? "▌ " : "  ", marker);
                } else {
                    line.append(" ", marker);
                }

                int const label_width = append_clipped(line, row.label, label_col, label);
                if (row.hint.empty()) {
                    append_spaces(line, content_width - gutter_width - label_width, row_bg);
                } else {
                    int const gap  = std::max(2, label_col - label_width + 2);
                    int const room = std::max(0, content_width - gutter_width - label_width - gap);
                    append_spaces(line, gap, row_bg);
                    int const hint_width = append_clipped(line, row.hint, room, hint);
                    append_spaces(line, content_width - gutter_width - label_width - gap - hint_width, row_bg);
                }
                lines.push_back(std::move(line));
            }
        }

        constexpr int        kMaxChildren = 5;
        std::vector<element> children;
        children.reserve(kMaxChildren);
        if (options.has_query) {
            children.push_back(text({make_query_line(options.query, options.query_placeholder, theme)}, kQueryRows, 0));
        }
        if (!options.header.empty()) {
            std::vector<styled_line> header(options.header.begin(), options.header.end());
            element                  node = text(std::move(header), static_cast<int>(options.header.size()), 0);
            node.wrap                     = false;
            children.push_back(std::move(node));
        }
        element list_node = text(std::move(lines), 0, 1);
        list_node.wrap    = false;
        children.push_back(std::move(list_node));
        if (!options.trailing.empty()) {
            std::vector<styled_line> trailing_lines(options.trailing.begin(), options.trailing.end());
            element node = text(std::move(trailing_lines), static_cast<int>(options.trailing.size()), 0);
            node.wrap    = false;
            children.push_back(std::move(node));
        }
        if (options.show_footer) {
            styled_line footer = make_footer_line(content_width, start, visible, row_count, options.footer, theme);
            children.push_back(text({std::move(footer)}, kFooterRows, 0));
        }

        element content = box(direction::vertical, std::move(children), 0, 1);
        content.pad_x   = 1;
        content.pad_y   = 1;
        paint_panel_rect(target, area, options.title, theme, std::move(content));
        return area;
    }

} // namespace dana::tui::detail
