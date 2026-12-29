#include "../../types.hpp"
#include "../app.hpp"
#include "../detail/formatting.hpp"
#include "helpers.hpp"
#include "list.hpp"

#include <algorithm>
#include <cstddef>
#include <string>
#include <utility>

namespace dana::tui {

    namespace {

        constexpr int kPermissionInputLimit = 200;

        constexpr int kPermissionPanelWidth = 72;

    } // namespace

    void app::build_permission(screen& target, int width, int height) {
        overlay_rows_.clear();
        overlay_rows_.reserve(permission_.options.size());
        for (auto const& option : permission_.options) {
            overlay_rows_.emplace_back(option.name.empty() ? option.id : option.name, option.kind);
        }

        overlay_header_.clear();
        overlay_header_.push_back(
          detail::make_line(permission_.title.empty() ? "Permission required" : permission_.title,
                            theme_.base().with_fg(theme_.tool).with_attrs(attr_bold).with_bg(theme_.panel)));
        if (!permission_.name.empty()) {
            overlay_header_.push_back(
              detail::make_line("tool: " + permission_.name, theme_.dim().with_bg(theme_.panel)));
        }
        if (!permission_.raw_input.is_null()) {
            std::string input = permission_.raw_input.dump();
            if (input.size() > kPermissionInputLimit) {
                input = input.substr(0, kPermissionInputLimit) + "…";
            }
            overlay_header_.push_back(detail::make_line(input, theme_.code_style()));
        }

        detail::list_overlay options;
        options.title       = "Permission";
        options.footer      = "Enter select · Esc close";
        options.rows        = overlay_rows_;
        options.header      = overlay_header_;
        options.lines       = &overlay_lines_;
        options.state       = &list_;
        options.panel_width = kPermissionPanelWidth;
        (void) detail::paint_list_overlay(target, width, height, options, theme_);
    }

    bool app::handle_permission_key(key_event const& event) {
        int const count = static_cast<int>(permission_.options.size());
        if (detail::list_navigate(event, count, list_, detail::list_selection::single)) {
            return true;
        }
        if (event.kind == key_kind::enter) {
            if (has_permission_ && list_.index >= 0 && std::cmp_less(list_.index, permission_.options.size())) {
                auto const option = permission_.options.at(static_cast<std::size_t>(list_.index)).id;
                client_->respond_permission(permission_.id, option);
                has_permission_ = false;
                overlay_        = overlay::none;
            }
            return true;
        }
        return true;
    }

} // namespace dana::tui
