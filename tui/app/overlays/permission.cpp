#include "../../types.hpp"
#include "../../ui/element.hpp"
#include "../app.hpp"
#include "../detail/formatting.hpp"
#include "helpers.hpp"

#include <algorithm>

namespace dana::tui {

    namespace {

        constexpr int kPermissionInputLimit = 200;

        constexpr int kPermissionContentWidth = 50;

        constexpr int kPermissionPanelWidth = 60;

        constexpr int kPermissionPanelHeight = 18;

    } // namespace

    void app::build_permission(screen& target, int width, int height) {
        std::vector<std::pair<std::string, std::string>> rows;
        rows.reserve(permission_.options.size());
        for (auto const& option : permission_.options) {
            rows.emplace_back(option.name.empty() ? option.id : option.name, option.kind);
        }

        std::vector<styled_line> header;
        header.push_back(
          detail::make_line(permission_.title.empty() ? "Permission required" : permission_.title,
                            theme_.base().with_fg(theme_.tool).with_attrs(attr_bold).with_bg(theme_.panel)));
        if (!permission_.name.empty()) {
            header.push_back(detail::make_line("tool: " + permission_.name, theme_.dim().with_bg(theme_.panel)));
        }
        if (!permission_.raw_input.is_null()) {
            std::string input = permission_.raw_input.dump();
            if (input.size() > kPermissionInputLimit) {
                input = input.substr(0, kPermissionInputLimit) + "…";
            }
            header.push_back(detail::make_line(input, theme_.code_style()));
        }

        element content = box(
          direction::vertical,
          {
            text(header, 0, 0),
            text(detail::list_lines(rows,
                                    overlay_index_,
                                    theme_.panel_style(),
                                    theme_.base().with_bg(theme_.selection),
                                    kPermissionContentWidth),
                 0,
                 1),
          },
          0,
          1);
        content.pad_x = 1;
        content.pad_y = 1;

        element panel = box(direction::vertical, {std::move(content)}, 0, 1);
        panel.border  = true;
        panel.title   = "Permission";
        panel.st      = theme_.panel_style();
        layout(panel, detail::centered(width, height, kPermissionPanelWidth, kPermissionPanelHeight));
        paint(panel, target);
    }

    bool app::handle_permission_key(key_event const& event) {
        if (event.kind == key_kind::up) {
            overlay_index_ = std::max(0, overlay_index_ - 1);
            return true;
        }
        if (event.kind == key_kind::down) {
            overlay_index_ += 1;
            return true;
        }
        if (event.kind == key_kind::enter) {
            if (has_permission_ && overlay_index_ >= 0 && std::cmp_less(overlay_index_, permission_.options.size())) {
                auto const option = permission_.options.at(static_cast<std::size_t>(overlay_index_)).id;
                client_->respond_permission(permission_.id, option);
                has_permission_ = false;
                overlay_        = overlay::none;
            }
            return true;
        }
        return true;
    }

} // namespace dana::tui
