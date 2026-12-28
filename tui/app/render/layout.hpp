#ifndef DANA_TUI_APP_RENDER_LAYOUT_HPP
#define DANA_TUI_APP_RENDER_LAYOUT_HPP

// Chat-block layout primitives shared by the render and overlay code.

#include "../../text.hpp"
#include "../../types.hpp"

#include <string_view>
#include <vector>

namespace dana::tui::detail {

    void push_block_line(
      std::vector<styled_line>& out,
      styled_line const&        content,
      int                       width,
      style const&              background,
      style const&              bar,
      int                       inset,
      std::string_view          bar_glyph = "▌");

    void push_block(
      std::vector<styled_line>& out,
      std::vector<styled_line>  content,
      int                       width,
      style const&              background,
      style const&              bar,
      int                       inset,
      bool                      wrap_content = true,
      std::string_view          bar_glyph    = "▌");

    void push_inset(
      std::vector<styled_line>& out,
      std::vector<styled_line>  content,
      int                       width,
      style const&              background,
      int                       inset,
      bool                      wrap_content = true);

} // namespace dana::tui::detail

#endif // DANA_TUI_APP_RENDER_LAYOUT_HPP
