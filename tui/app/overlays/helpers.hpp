#ifndef DANA_TUI_APP_OVERLAYS_HELPERS_HPP
#define DANA_TUI_APP_OVERLAYS_HELPERS_HPP

// Shared panel helpers for centered overlays and list rows.

#include "../../text.hpp"
#include "../../types.hpp"

#include <string>
#include <utility>
#include <vector>

namespace dana::tui::detail {

    [[nodiscard]] rect                     centered(int width, int height, int panel_width, int panel_height);
    [[nodiscard]] std::vector<styled_line> list_lines(
      std::vector<std::pair<std::string, std::string>> const& items,
      int                                                     selected,
      style const&                                            base,
      style const&                                            highlight,
      int                                                     width);

} // namespace dana::tui::detail

#endif // DANA_TUI_APP_OVERLAYS_HELPERS_HPP
