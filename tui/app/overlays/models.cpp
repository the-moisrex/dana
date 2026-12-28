#include "../../types.hpp"
#include "../../ui/element.hpp"
#include "../app.hpp"
#include "../detail/formatting.hpp"
#include "helpers.hpp"

#include <algorithm>

namespace dana::tui {

    namespace {

        constexpr int kModelsContentWidth = 64;

        constexpr int kModelsPanelWidth = 72;

        constexpr int kModelsPanelHeight = 20;

    } // namespace

    void app::open_models() {
        dismiss_completions();
        refresh_models();
        overlay_       = overlay::models;
        overlay_index_ = 0;
    }

    void app::build_models(screen& target, int width, int height) {
        std::vector<std::pair<std::string, std::string>> rows;
        rows.reserve(models_.size());
        for (auto const& model : models_) {
            rows.emplace_back(model, model == model_ ? "current" : "");
        }
        if (rows.empty()) {
            rows.emplace_back(provider_.empty() ? "(chain mode — relaunch with --provider NAME)"
                                                : "(no models — check provider credentials)",
                              "");
        }

        element content = box(
          direction::vertical,
          {
            text(detail::list_lines(rows,
                                    overlay_index_,
                                    theme_.panel_style(),
                                    theme_.base().with_bg(theme_.selection),
                                    kModelsContentWidth),
                 0,
                 1),
            text({detail::make_line("Enter select · Esc close", theme_.dim().with_bg(theme_.panel))}, 1, 0),
          },
          0,
          1);
        content.pad_x = 1;
        content.pad_y = 1;

        element panel = box(direction::vertical, {std::move(content)}, 0, 1);
        panel.border  = true;
        panel.title   = "Model — " + provider_;
        panel.st      = theme_.panel_style();
        layout(panel, detail::centered(width, height, kModelsPanelWidth, kModelsPanelHeight));
        paint(panel, target);
    }

    bool app::handle_models_key(key_event const& event) {
        if (event.kind == key_kind::up) {
            overlay_index_ = std::max(0, overlay_index_ - 1);
            return true;
        }
        if (event.kind == key_kind::down) {
            overlay_index_ += 1;
            return true;
        }
        if (event.kind == key_kind::enter) {
            if (overlay_index_ >= 0 && std::cmp_less(overlay_index_, models_.size())) {
                auto const model = models_.at(static_cast<std::size_t>(overlay_index_));
                overlay_         = overlay::none;
                restart_agent(model);
            }
            return true;
        }
        return true;
    }

} // namespace dana::tui
