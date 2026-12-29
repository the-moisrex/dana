#include "../../types.hpp"
#include "../app.hpp"
#include "../detail/formatting.hpp"
#include "helpers.hpp"
#include "list.hpp"

#include <algorithm>
#include <cstddef>
#include <string>

namespace dana::tui {

    namespace {

        constexpr int kModelsPanelWidth = 72;

    } // namespace

    void app::open_models() {
        dismiss_completions();
        refresh_models();
        overlay_ = overlay::models;
        list_    = {};
    }

    void app::build_models(screen& target, int width, int height) {
        overlay_rows_.clear();
        overlay_rows_.reserve(models_.size());
        for (auto const& model : models_) {
            overlay_rows_.emplace_back(model, model == model_ ? "current" : "");
        }

        std::string const    title = "Model — " + provider_;
        detail::list_overlay options;
        options.title       = title;
        options.footer      = "Enter select · Esc close";
        options.empty_label = provider_.empty() ? "(chain mode — relaunch with --provider NAME)"
                                                : "(no models — check provider credentials)";
        options.rows        = overlay_rows_;
        options.lines       = &overlay_lines_;
        options.state       = &list_;
        options.panel_width = kModelsPanelWidth;
        (void) detail::paint_list_overlay(target, width, height, options, theme_);
    }

    bool app::handle_models_key(key_event const& event) {
        int const count = static_cast<int>(models_.size());
        if (detail::list_navigate(event, count, list_, detail::list_selection::single)) {
            return true;
        }
        if (event.kind == key_kind::enter) {
            if (list_.index >= 0 && std::cmp_less(list_.index, models_.size())) {
                auto const model = models_.at(static_cast<std::size_t>(list_.index));
                overlay_         = overlay::none;
                restart_agent(model);
            }
            return true;
        }
        return true;
    }

} // namespace dana::tui
