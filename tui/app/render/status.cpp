#include "../../../core/fs.hpp"
#include "../app.hpp"
#include "../detail/agent.hpp"
#include "../detail/formatting.hpp"
#include "layout.hpp"

namespace dana::tui {

    namespace {

        constexpr int kStatusPathWidth = 40;

        constexpr std::array<std::string_view, 10> kSpinnerFrames = {"⠋", "⠙", "⠹", "⠸", "⠼", "⠴", "⠦", "⠧", "⠇", "⠏"};

    } // namespace

    std::vector<styled_line> app::status_lines() const {
        style const dim     = theme_.dim().with_bg(theme_.panel);
        style const surface = theme_.panel_style();
        style const bar     = theme_.accent_style().with_fg(agent_color()).with_bg(theme_.panel);
        int const   inset   = 2;
        int const   width   = term_->width();
        int const   inner   = std::max(1, width - 1 - inset);

        std::string right;
        if (!busy_ && !status_.empty()) {
            right = status_ + "  ";
        }

        // The working animation lives on the left, ahead of the agent badge, so
        // it reads as activity instead of a right-aligned status.
        styled_line line;
        if (busy_) {
            std::string_view const frame =
              kSpinnerFrames.at(static_cast<std::size_t>(spinner_) % kSpinnerFrames.size());
            line.append(frame, style{.fg = theme_.accent, .bg = theme_.panel, .attrs = attr_bold});
            line.append(" working", style{.fg = theme_.accent, .bg = theme_.panel});
            line.append(" · ", dim);
        }
        // The agent badge keeps its own color in the status bar too, so the
        // active controller is visible even in chain mode (no model line).
        if (!agent_.empty()) {
            line.append(agent_label(), style{.fg = agent_color(), .bg = theme_.panel, .attrs = attr_bold});
            line.append(" · ", dim);
        }
        std::string provider_model;
        if (!provider_.empty()) {
            provider_model = provider_;
        }
        if (!model_.empty()) {
            if (!provider_model.empty()) {
                provider_model += '/';
            }
            provider_model += model_;
        }
        if (!provider_model.empty()) {
            line.append(provider_model, dim);
            line.append(" · ", dim);
        }
        line.append(fs::short_path(options_.cwd, kStatusPathWidth), dim);
        if (git_.repo) {
            line.append(":", dim);
            line.append(git_.branch, style{.fg = theme_.accent, .bg = theme_.panel});
            if (!git_.changes.empty() && git_.changes != "clean") {
                line.append(git_.changes, style{.fg = theme_.warning, .bg = theme_.panel});
            }
        }
        auto const total_tokens = total_tokens_ > 0 ? total_tokens_ : input_tokens_ + output_tokens_;
        bool const has_percent  = context_limit_ > 0 && context_tokens_ > 0;
        if (total_tokens > 0 || has_percent) {
            line.append(" · ", dim);
            if (total_tokens > 0) {
                line.append(format_tokens(total_tokens) + " tok", dim);
            }
            if (has_percent) {
                if (total_tokens > 0) {
                    line.append(" · ", dim);
                }
                auto const percent = std::clamp(
                  std::llround(static_cast<double>(context_tokens_) * 100.0 / static_cast<double>(context_limit_)),
                  0LL,
                  100LL);
                line.append(std::to_string(percent) + "% ctx", dim);
            }
        }

        int const available = std::max(0, inner - static_cast<int>(right.size()));
        if (line.width() > available) {
            // Clip span-by-span so the agent badge keeps its color even when
            // the working directory and git details overflow the row.
            line = detail::clip_styled_line(line, available);
        }

        int const padding = std::max(0, inner - line.width() - static_cast<int>(right.size()));
        line.append(std::string(static_cast<std::size_t>(padding), ' '), dim);
        line.append(right, dim);

        // The status bar is a chat block like the composer: an accent bar, a
        // 2-cell inset, and one blank padding line above and below the text.
        std::vector<styled_line> out;
        detail::push_block_line(out, styled_line{}, width, surface, bar, inset);
        detail::push_block_line(out, line, width, surface, bar, inset);
        detail::push_block_line(out, styled_line{}, width, surface, bar, inset);
        return out;
    }

} // namespace dana::tui
