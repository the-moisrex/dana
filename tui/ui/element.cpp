#include "element.hpp"

#include <algorithm>
#include <utility>

namespace dana::tui {

    element box(direction dir, std::vector<element> children, int height, int flex) {
        element out;
        out.k        = element::kind::box;
        out.dir      = dir;
        out.height   = height;
        out.flex     = flex;
        out.children = std::move(children);
        return out;
    }

    element text(std::vector<styled_line> lines, int height, int flex) {
        element out;
        out.k      = element::kind::text;
        out.height = height;
        out.flex   = flex;
        out.lines  = std::move(lines);
        return out;
    }

    element fill(style const& st, int height, int flex) {
        element out;
        out.k      = element::kind::fill;
        out.height = height;
        out.flex   = flex;
        out.st     = st;
        return out;
    }

    element spacer(int flex) {
        element out;
        out.k    = element::kind::spacer;
        out.flex = flex;
        return out;
    }

    void layout(element& node, rect const& area) {
        node.r = area;
        if (node.k != element::kind::box) {
            return;
        }

        rect inner = area;
        if (node.border) {
            inner.x += 1;
            inner.y += 1;
            inner.w -= 2;
            inner.h -= 2;
        }
        inner.x += node.pad_x;
        inner.y += node.pad_y;
        inner.w -= node.pad_x * 2;
        inner.h -= node.pad_y * 2;
        inner.w  = std::max(0, inner.w);
        inner.h  = std::max(0, inner.h);

        if (node.dir == direction::vertical) {
            int fixed = 0;
            int flex  = 0;
            for (auto const& child : node.children) {
                if (child.height > 0) {
                    fixed += child.height;
                } else {
                    flex += std::max(1, child.flex);
                }
            }
            int const remaining = std::max(0, inner.h - fixed);
            int       y         = inner.y;
            int       index     = 0;
            int const count     = static_cast<int>(node.children.size());
            for (auto& child : node.children) {
                int height = child.height;
                if (height <= 0) {
                    int const share      = flex > 0 ? remaining * std::max(1, child.flex) / flex : 0;
                    // Give the last flex child any integer-division remainder.
                    bool const last_flex = index + 1 == count;
                    height               = last_flex ? std::max(0, inner.y + inner.h - y) : share;
                }
                layout(child, rect{.x = inner.x, .y = y, .w = inner.w, .h = std::max(0, height)});
                y += height;
                ++index;
            }
            return;
        }

        int fixed = 0;
        int flex  = 0;
        for (auto const& child : node.children) {
            if (child.width > 0) {
                fixed += child.width;
            } else {
                flex += std::max(1, child.flex);
            }
        }
        int const remaining = std::max(0, inner.w - fixed);
        int       x         = inner.x;
        int       index     = 0;
        int const count     = static_cast<int>(node.children.size());
        for (auto& child : node.children) {
            int width = child.width;
            if (width <= 0) {
                int const  share     = flex > 0 ? remaining * std::max(1, child.flex) / flex : 0;
                bool const last_flex = index + 1 == count;
                width                = last_flex ? std::max(0, inner.x + inner.w - x) : share;
            }
            layout(child, rect{.x = x, .y = inner.y, .w = std::max(0, width), .h = inner.h});
            x += width;
            ++index;
        }
    }

    namespace {

        void paint_border(element const& node, screen& target) {
            if (node.r.w < 2 || node.r.h < 2) {
                return;
            }
            style const st = node.st;
            int const   x  = node.r.x;
            int const   y  = node.r.y;
            int const   w  = node.r.w;
            int const   h  = node.r.h;

            target.put(x, y, U'┌', st);
            target.put(x + w - 1, y, U'┐', st);
            target.put(x, y + h - 1, U'└', st);
            target.put(x + w - 1, y + h - 1, U'┘', st);
            target.hline(x + 1, y, w - 2, U'─', st);
            target.hline(x + 1, y + h - 1, w - 2, U'─', st);
            target.vline(x, y + 1, h - 2, U'│', st);
            target.vline(x + w - 1, y + 1, h - 2, U'│', st);

            if (!node.title.empty() && w > 4) {
                std::string const label = " " + node.title + " ";
                target.text(x + 1, y, label, st, w - 2);
            }
        }

        void paint_text(element const& node, screen& target) {
            if (node.r.w <= 0 || node.r.h <= 0) {
                return;
            }
            auto lines = node.wrap ? wrap_lines(node.lines, node.r.w) : node.lines;

            int start = node.scroll;
            if (node.bottom) {
                start = std::max(0, static_cast<int>(lines.size()) - node.r.h - node.scroll);
            }
            start = std::max(0, start);

            int row   = node.r.y;
            int drawn = 0;
            for (auto index = static_cast<std::size_t>(start); index < lines.size() && drawn < node.r.h; ++index) {
                int column = node.r.x;
                for (auto const& span : lines[index].spans) {
                    if (column >= node.r.x + node.r.w) {
                        break;
                    }
                    target.text(column, row, span.text, span.st, node.r.x + node.r.w - column);
                    column += visible_width(span.text);
                }
                ++row;
                ++drawn;
            }
        }

    } // namespace

    void paint(element const& node, screen& target) {
        switch (node.k) {
            case element::kind::box:
                // A bordered box (overlays, completion panel) must cover what
                // is behind it even when its background is the terminal default.
                if (node.st.bg.type != color::kind::def || node.border) {
                    target.fill(node.r, U' ', node.st);
                }
                if (node.border) {
                    paint_border(node, target);
                }
                for (auto const& child : node.children) {
                    paint(child, target);
                }
                return;
            case element::kind::text: paint_text(node, target); return;
            case element::kind::fill: target.fill(node.r, U' ', node.st); return;
            case element::kind::spacer: return;
        }
    }

} // namespace dana::tui
