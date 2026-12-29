#include "../../types.hpp"
#include "../app.hpp"
#include "../detail/formatting.hpp"
#include "helpers.hpp"
#include "list.hpp"

#include <array>
#include <cstddef>

namespace dana::tui {

    namespace {

        constexpr int kHelpPanelWidth = detail::kDefaultPanelWidth;

        constexpr std::array<detail::list_row, 23> kHelpRows{
          {
           {"Ctrl+P", "command palette"},      {"Ctrl+R", "search history"},
           {"Ctrl+N", "new session"},          {"Ctrl+Tab", "next tab"},
           {"Ctrl+Shift+Tab", "previous tab"}, {"Ctrl+O", "sessions"},
           {"Ctrl+M", "model picker"},         {"Shift+Tab", "switch agent"},
           {"Ctrl+L", "clear transcript"},     {"Ctrl+C/D", "clear / cancel / quit"},
           {"Esc Esc", "interrupt turn"},      {"Enter/Alt/Shift+Enter", "send / newline"},
           {"Ctrl+J", "newline fallback"},     {"Alt/Ctrl+Backspace", "delete last word"},
           {"Tab", "accept completion"},       {"/ @ .", "complete command/file/tool"},
           {"PgUp/PgDn", "scroll transcript"}, {"Ctrl+E", "toggle folds"},
           {"Ctrl+Home/End", "top / bottom"},  {"Drag", "select + copy text"},
           {"Edge", "drag auto-scroll"},       {"Right-click", "selection menu"},
           {"Esc", "close overlay"},
           },
        };

    } // namespace

    void app::open_help() {
        dismiss_completions();
        overlay_ = overlay::help;
        list_    = {};
    }

    void app::build_help(screen& target, int width, int height) {
        detail::list_overlay options;
        options.title       = "Keys";
        options.footer      = "Esc close · ↑↓ scroll";
        options.rows        = kHelpRows;
        options.lines       = &overlay_lines_;
        options.state       = &list_;
        options.panel_width = kHelpPanelWidth;
        options.selection   = detail::list_selection::none;
        options.show_marker = false;
        (void) detail::paint_list_overlay(target, width, height, options, theme_);
    }

    bool app::handle_help_key(key_event const& event) {
        if (detail::list_navigate(event, static_cast<int>(kHelpRows.size()), list_, detail::list_selection::none)) {
            return true;
        }
        if (event.kind == key_kind::character && event.ch == U'?') {
            overlay_ = overlay::none;
        }
        return true;
    }

} // namespace dana::tui
