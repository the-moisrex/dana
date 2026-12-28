#ifndef DANA_TUI_APP_RENDER_OUTPUT_HPP
#define DANA_TUI_APP_RENDER_OUTPUT_HPP

// Renders command output (`.list`, `.cli`, numbered `.read` listings) and
// applies the fold preview rules.

#include "../../markdown/markdown.hpp"
#include "../../text.hpp"
#include "../../types.hpp"
#include "../../ui/theme.hpp"

#include <string>
#include <vector>

namespace dana::tui::detail {

    struct output_render {
        std::vector<styled_line> lines;
        bool                     foldable     = false;
        int                      header_lines = 0;
    };

    [[nodiscard]] output_render render_output(
      std::string const&    text,
      int                   width,
      markdown_theme const& markdown,
      theme const&          ui_theme,
      bool                  expanded,
      bool                  plain,
      bool                  folded);

} // namespace dana::tui::detail

#endif // DANA_TUI_APP_RENDER_OUTPUT_HPP
