#include "../../types.hpp"
#include "../../ui/element.hpp"
#include "../app.hpp"
#include "../detail/formatting.hpp"
#include "helpers.hpp"

#include <algorithm>
#include <cstddef>
#include <string>
#include <utility>
#include <vector>

namespace dana::tui {

    namespace {

        constexpr int kPalettePanelWidth = 72;

        // Border (2) + vertical padding (2) + query row (1) + footer row (1).
        constexpr int kPaletteChrome = 6;

        struct palette_styles {
            style panel;
            style marker;
            style marker_selected;
            style label;
            style label_selected;
            style hint;
            style hint_selected;
        };

        std::vector<styled_line> palette_lines(
          std::vector<std::pair<std::string, std::string>> const& rows,
          int                                                     selected,
          int                                                     start,
          int                                                     visible,
          int                                                     width,
          palette_styles const&                                   styles) {
            int label_col = 0;
            for (auto const& row : rows) {
                label_col = std::max(label_col, visible_width(row.first));
            }
            label_col = std::min(label_col, std::max(4, width / 2));

            std::vector<styled_line> lines;
            int const                end = std::min(static_cast<int>(rows.size()), start + visible);
            for (int index = std::max(0, start); index < end; ++index) {
                auto const& row    = rows.at(static_cast<std::size_t>(index));
                bool const  is_sel = index == selected;
                style const row_bg = is_sel ? styles.label_selected.with_fg(styles.label.fg) : styles.panel;
                style const marker = is_sel ? styles.marker_selected : styles.marker;
                style const label  = is_sel ? styles.label_selected : styles.label;
                style const hint   = is_sel ? styles.hint_selected : styles.hint;

                std::string const clipped_label = detail::clip_to_width(row.first, label_col);
                int const         label_w       = visible_width(clipped_label);
                int const         gap           = std::max(2, label_col - label_w + 2);
                int const         room          = std::max(0, width - 2 - label_w - gap);
                std::string const clipped_hint  = detail::clip_to_width(row.second, room);

                styled_line out;
                out.append(is_sel ? "▌ " : "  ", marker);
                out.append(clipped_label, label);
                out.append(std::string(static_cast<std::size_t>(gap), ' '), row_bg);
                out.append(clipped_hint, hint);

                int const used = visible_width("  ") + label_w + gap + visible_width(clipped_hint);
                if (used < width) {
                    out.append(std::string(static_cast<std::size_t>(width - used), ' '), row_bg);
                }
                lines.push_back(std::move(out));
            }
            return lines;
        }

        styled_line
        palette_footer(int width, int start, int visible, int total, style const& dim_style, style const& count_style) {
            std::string left = "↑↓ move · Enter run · Esc close";
            std::string right;
            if (total > visible) {
                right = std::to_string(start + 1) + "–" + std::to_string(std::min(total, start + visible)) + " of " +
                        std::to_string(total);
            }

            int const right_w = visible_width(right);
            int const left_w  = visible_width(left);
            if (right_w > 0 && left_w + right_w + 2 > width) {
                left = detail::clip_to_width(left, std::max(0, width - right_w - 2));
            }
            int const left_used = visible_width(left);
            int const gap       = std::max(0, width - left_used - right_w);

            styled_line out;
            out.append(left, dim_style);
            out.append(std::string(static_cast<std::size_t>(gap), ' '), dim_style);
            out.append(right, count_style);
            return out;
        }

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
        bool const has_items = !rows.empty();
        if (!has_items) {
            rows.emplace_back("(no matching commands)", "");
        }

        int const  total      = static_cast<int>(items.size());
        int const  panel_w    = std::min(kPalettePanelWidth, std::max(1, width - 4));
        int const  desired_h  = static_cast<int>(rows.size()) + kPaletteChrome;
        rect const panel_rect = detail::centered(width, height, panel_w, desired_h);

        int const visible = std::max(1, panel_rect.h - kPaletteChrome);
        palette_visible_  = visible;

        int const selected = has_items ? std::clamp(palette_index_, 0, total - 1) : 0;
        int const start    = total > visible ? std::max(0, std::min(selected - visible + 1, total - visible)) : 0;

        int const   content_w = std::max(1, panel_rect.w - 4);
        styled_line query;
        query.append("> ", theme_.accent_style().with_bg(theme_.panel));
        query.append(palette_query_.empty() ? "type to filter" : palette_query_,
                     palette_query_.empty() ? theme_.dim().with_bg(theme_.panel) : theme_.base().with_bg(theme_.panel));

        palette_styles const styles{
          .panel           = theme_.panel_style(),
          .marker          = theme_.panel_style(),
          .marker_selected = theme_.accent_style().with_bg(theme_.selection),
          .label           = theme_.panel_style(),
          .label_selected  = theme_.accent_style().with_bg(theme_.selection),
          .hint            = theme_.dim().with_bg(theme_.panel),
          .hint_selected   = theme_.base().with_bg(theme_.selection),
        };

        element list =
          text(palette_lines(rows, has_items ? selected - start : -1, start, visible, content_w, styles), 0, 1);
        list.wrap = false;

        element content = box(
          direction::vertical,
          {
            text({query}, 1, 0),
            std::move(list),
            text(
              {
                palette_footer(content_w,
                               start,
                               visible,
                               total,
                               theme_.dim().with_bg(theme_.panel),
                               theme_.accent_style().with_bg(theme_.panel)),
              },
              1,
              0),
          },
          0,
          1);
        content.pad_x = 1;
        content.pad_y = 1;

        element panel = box(direction::vertical, {std::move(content)}, 0, 1);
        panel.border  = true;
        panel.title   = has_items && std::cmp_not_equal(total, commands_.size())
                          ? "Commands · " + std::to_string(total) + " of " + std::to_string(commands_.size())
                          : "Commands · " + std::to_string(total);
        panel.st      = theme_.panel_style();
        layout(panel, panel_rect);
        paint(panel, target);
    }

    bool app::handle_palette_key(key_event const& event) {
        auto const items       = filtered_commands();
        int const  count       = static_cast<int>(items.size());
        auto const clamp_index = [count](int index) {
            if (count <= 0) {
                return 0;
            }
            return std::clamp(index, 0, count - 1);
        };

        if (event.kind == key_kind::up) {
            palette_index_ = clamp_index(palette_index_ - 1);
            return true;
        }
        if (event.kind == key_kind::down) {
            palette_index_ = clamp_index(palette_index_ + 1);
            return true;
        }
        if (event.kind == key_kind::page_up) {
            palette_index_ = clamp_index(palette_index_ - std::max(1, palette_visible_));
            return true;
        }
        if (event.kind == key_kind::page_down) {
            palette_index_ = clamp_index(palette_index_ + std::max(1, palette_visible_));
            return true;
        }
        if (event.kind == key_kind::mouse && event.mouse.wheel) {
            palette_index_ = clamp_index(palette_index_ + event.mouse.wheel_dir * 3);
            return true;
        }
        if (event.kind == key_kind::enter) {
            if (!items.empty() && palette_index_ >= 0 && palette_index_ < count) {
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
