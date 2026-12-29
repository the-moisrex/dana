#ifndef DANA_TUI_APP_OVERLAYS_LIST_HPP
#define DANA_TUI_APP_OVERLAYS_LIST_HPP

// Shared list-overlay rendering and navigation. Every list popup (palette,
// sessions, models, themes, turns, history, permission, question, help and the
// context menu) builds a span of `list_row` views and paints through
// `paint_list_overlay`, so sizing, scrolling, alignment and selection stay
// consistent across the whole TUI.

#include "../../screen/screen.hpp"
#include "../../text.hpp"
#include "../../types.hpp"
#include "../../ui/element.hpp"
#include "../../ui/theme.hpp"

#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

namespace dana::tui::detail {

    inline constexpr int kDefaultPanelWidth = 72;

    struct [[nodiscard]] list_row {
        std::string_view label;          // NOLINT(misc-non-private-member-variables-in-classes)
        std::string_view hint;           // NOLINT(misc-non-private-member-variables-in-classes)
        bool             enabled = true; // NOLINT(misc-non-private-member-variables-in-classes)

        constexpr list_row() = default;

        // NOLINTNEXTLINE
        constexpr list_row(std::string_view row_label, std::string_view row_hint = {}, bool row_enabled = true)
          : label(row_label),
            hint(row_hint),
            enabled(row_enabled) {}
    };

    struct [[nodiscard]] list_state {
        int index   = 0;
        int visible = 0;
        int scroll  = 0;
    };

    enum struct [[nodiscard]] list_placement : std::uint8_t {
        centered,
        anchored,
    };

    enum struct [[nodiscard]] list_selection : std::uint8_t {
        none,
        single,
    };

    struct [[nodiscard]] list_overlay {
        std::string_view             title;
        std::string_view             footer;
        std::string_view             empty_label;
        std::string_view             query;
        std::string_view             query_placeholder;
        std::span<list_row const>    rows;
        std::span<styled_line const> header;
        std::span<styled_line const> trailing;
        std::vector<styled_line>*    lines       = nullptr;
        list_state*                  state       = nullptr;
        int                          panel_width = kDefaultPanelWidth;
        int                          anchor_x    = 0;
        int                          anchor_y    = 0;
        list_placement               placement   = list_placement::centered;
        list_selection               selection   = list_selection::single;
        bool                         has_query   = false;
        bool                         show_footer = true;
        bool                         show_marker = true;
    };

    // Paint a bordered list panel and return the rectangle it occupied.
    [[nodiscard]] rect
    paint_list_overlay(screen& target, int width, int height, list_overlay const& options, theme const& theme);

    // Handle Up/Down/PageUp/PageDown/mouse-wheel navigation. Returns true when
    // the event was consumed. For `list_selection::none` the state's scroll
    // offset moves instead of its index.
    [[nodiscard]] bool list_navigate(key_event const& event, int count, list_state& state, list_selection selection);

    // Paint the shared panel chrome (border, title, padding) around a content
    // element. Used by non-list overlays such as Rename.
    [[nodiscard]] rect paint_panel(
      screen&          target,
      int              width,
      int              height,
      int              panel_width,
      int              panel_height,
      std::string_view title,
      theme const&     theme,
      element          content);

} // namespace dana::tui::detail

#endif // DANA_TUI_APP_OVERLAYS_LIST_HPP
