

#include "layout.hpp"

#include "../../text.hpp"
#include "../../types.hpp"

#include <algorithm>
#include <string>
#include <string_view>
#include <vector>

namespace dana::tui::detail {

    namespace {

        void append_clipped(styled_line& row, std::string_view text, style const& text_style, int columns) {
            if (columns <= 0) {
                return;
            }
            if (visible_width(text) <= columns) {
                row.append(text, text_style);
                return;
            }
            std::string out;
            int         used = 0;
            for (char32_t const codepoint : decode_utf8(text)) {
                int const width = codepoint_width(codepoint);
                if (used + width > columns) {
                    break;
                }
                out  += encode_utf8(codepoint);
                used += width;
            }
            row.append(out, text_style);
        }

    } // namespace

    void push_block_line(
      std::vector<styled_line>& out,
      styled_line const&        content,
      int                       width,
      style const&              background,
      style const&              bar,
      int                       inset,
      std::string_view          bar_glyph) {
        int const   inner = std::max(1, width - 1 - inset);
        styled_line row;
        row.append(bar_glyph, bar);
        row.append(std::string(static_cast<std::size_t>(inset), ' '), background);
        int used = 0;
        for (auto const& span : content.spans) {
            if (used >= inner) {
                break;
            }
            // Keep an explicit span background (code blocks, inline code);
            // only fall back to the block background when the span has none.
            style span_style = span.st;
            if (span_style.bg.type == color::kind::def) {
                span_style.bg = background.bg;
            }
            int const room = inner - used;
            append_clipped(row, span.text, span_style, room);
            used += std::min(visible_width(span.text), room);
        }
        int const fill = std::max(0, inner - used);
        row.append(std::string(static_cast<std::size_t>(fill), ' '), background);
        out.push_back(std::move(row));
    }

    void push_block(
      std::vector<styled_line>& out,
      std::vector<styled_line>  content,
      int                       width,
      style const&              background,
      style const&              bar,
      int                       inset,
      bool                      wrap_content,
      std::string_view          bar_glyph) {
        int const inner = std::max(1, width - 1 - inset);
        if (wrap_content) {
            content = wrap_lines(content, inner);
        }
        push_block_line(out, styled_line{}, width, background, bar, inset, bar_glyph);
        for (auto const& line : content) {
            push_block_line(out, line, width, background, bar, inset, bar_glyph);
        }
        push_block_line(out, styled_line{}, width, background, bar, inset, bar_glyph);
    }

    void push_inset(
      std::vector<styled_line>& out,
      std::vector<styled_line>  content,
      int                       width,
      style const&              background,
      int                       inset,
      bool                      wrap_content) {
        int const inner = std::max(1, width - 1 - inset);
        if (wrap_content) {
            content = wrap_lines(content, inner);
        }
        for (auto const& line : content) {
            styled_line row;
            row.append(std::string(static_cast<std::size_t>(1 + inset), ' '), background);
            int used = 0;
            for (auto const& span : line.spans) {
                if (used >= inner) {
                    break;
                }
                int const room = inner - used;
                append_clipped(row, span.text, span.st, room);
                used += std::min(visible_width(span.text), room);
            }
            out.push_back(std::move(row));
        }
    }

} // namespace dana::tui::detail
