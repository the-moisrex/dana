#include "../../types.hpp"
#include "../../ui/element.hpp"
#include "../app.hpp"
#include "../detail/formatting.hpp"
#include "helpers.hpp"

#include <algorithm>

namespace dana::tui {

    namespace {

        constexpr int kHelpContentWidth = 40;

        constexpr int kHelpPanelWidth = 52;

        constexpr int kHelpPanelHeight = 25;

    } // namespace

    void app::open_help() {
        dismiss_completions();
        overlay_       = overlay::help;
        overlay_index_ = 0;
    }

    void app::build_help(screen& target, int width, int height) {
        std::vector<std::pair<std::string, std::string>> const rows{
          {               "Ctrl+P",            "command palette"},
          {               "Ctrl+R",             "search history"},
          {               "Ctrl+N",                "new session"},
          {             "Ctrl+Tab",                   "next tab"},
          {       "Ctrl+Shift+Tab",               "previous tab"},
          {               "Ctrl+O",                   "sessions"},
          {               "Ctrl+M",               "model picker"},
          {            "Shift+Tab",               "switch agent"},
          {               "Ctrl+L",           "clear transcript"},
          {             "Ctrl+C/D",      "clear / cancel / quit"},
          {              "Esc Esc",             "interrupt turn"},
          {"Enter/Alt/Shift+Enter",             "send / newline"},
          {               "Ctrl+J",           "newline fallback"},
          {   "Alt/Ctrl+Backspace",           "delete last word"},
          {                  "Tab",          "accept completion"},
          {                "/ @ .", "complete command/file/tool"},
          {            "PgUp/PgDn",          "scroll transcript"},
          {               "Ctrl+E",               "toggle folds"},
          {        "Ctrl+Home/End",               "top / bottom"},
          {                 "Drag",         "select + copy text"},
          {                 "Edge",           "drag auto-scroll"},
          {          "Right-click",             "selection menu"},
          {                  "Esc",              "close overlay"},
        };

        element content =
          box(direction::vertical,
              {text(detail::list_lines(rows, -1, theme_.panel_style(), theme_.panel_style(), kHelpContentWidth), 0, 1)},
              0,
              1);
        content.pad_x = 1;
        content.pad_y = 1;

        element panel = box(direction::vertical, {std::move(content)}, 0, 1);
        panel.border  = true;
        panel.title   = "Keys";
        panel.st      = theme_.panel_style();
        layout(panel, detail::centered(width, height, kHelpPanelWidth, kHelpPanelHeight));
        paint(panel, target);
    }

    bool app::handle_help_key(key_event const& event) {
        if (event.kind == key_kind::character && event.ch == U'?') {
            overlay_ = overlay::none;
        }
        return true;
    }

} // namespace dana::tui
