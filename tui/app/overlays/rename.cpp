#include "../../types.hpp"
#include "../../ui/element.hpp"
#include "../app.hpp"
#include "../detail/formatting.hpp"
#include "helpers.hpp"

#include <algorithm>

namespace dana::tui {

    namespace {

        constexpr int kRenameContentWidth = 64;

        constexpr int kRenamePanelWidth = 72;

        constexpr int kRenamePanelHeight = 7;

    } // namespace

    void app::build_rename(screen& target, int width, int height) {
        std::string shown = rename_.text();
        if (shown.empty()) {
            shown = "(untitled)";
        }
        shown = detail::clip_to_width(shown, kRenameContentWidth);

        element content = box(
          direction::vertical,
          {
            text({detail::make_line("Session title", theme_.dim().with_bg(theme_.panel))}, 1, 0),
            text({detail::make_line(shown, theme_.base().with_bg(theme_.panel))}, 1, 0),
            text({detail::make_line("Enter save · Esc cancel", theme_.dim().with_bg(theme_.panel))}, 1, 0),
          },
          0,
          1);
        content.pad_x = 1;
        content.pad_y = 1;

        element panel = box(direction::vertical, {std::move(content)}, 0, 1);
        panel.border  = true;
        panel.title   = "Rename session";
        panel.st      = theme_.panel_style();
        layout(panel, detail::centered(width, height, kRenamePanelWidth, kRenamePanelHeight));
        paint(panel, target);
    }

    bool app::handle_rename_key(key_event const& event) {
        if (event.kind == key_kind::enter) {
            commit_rename();
            return true;
        }
        if (event.kind == key_kind::backspace) {
            if ((event.mods & (mod_alt | mod_ctrl)) != 0) {
                rename_.backspace_word();
            } else {
                rename_.backspace();
            }
            return true;
        }
        if (event.kind == key_kind::del) {
            rename_.delete_forward();
            return true;
        }
        if (event.kind == key_kind::left) {
            rename_.move_left((event.mods & mod_ctrl) != 0);
            return true;
        }
        if (event.kind == key_kind::right) {
            rename_.move_right((event.mods & mod_ctrl) != 0);
            return true;
        }
        if (event.kind == key_kind::home) {
            rename_.home();
            return true;
        }
        if (event.kind == key_kind::end) {
            rename_.end();
            return true;
        }
        if (event.kind == key_kind::character) {
            rename_.insert(encode_utf8(event.ch));
            return true;
        }
        return true;
    }

} // namespace dana::tui
