#include "../../../ui/components/input.hpp"
#include "../../markdown/markdown.hpp"
#include "../app.hpp"
#include "../detail/agent.hpp"
#include "../detail/chain.hpp"
#include "../detail/formatting.hpp"
#include "layout.hpp"

namespace dana::tui {

    namespace {

        // A smooth braille spinner for the status bar. Ten frames keep the
        // motion continuous without the visible jump of the old `|/-\`.
        constexpr std::array<std::string_view, 10> kSpinnerFrames = {"⠋", "⠙", "⠹", "⠸", "⠼", "⠴", "⠦", "⠧", "⠇", "⠏"};

    } // namespace

    std::vector<styled_line> app::hint_lines(int width) const {
        if (!conversation_empty()) {
            return {};
        }
        constexpr std::string_view kHint  = "Ctrl+P";
        int const                  hint_w = visible_width(kHint);
        int const                  pad    = std::max(0, (width - hint_w) / 2);
        styled_line                line;
        line.append(std::string(static_cast<std::size_t>(pad), ' '), theme_.base());
        line.append(kHint, theme_.dim());
        return {std::move(line)};
    }

    std::vector<styled_line> app::composer_lines(int width) const {
        style const surface = theme_.surface_style();
        style const bar     = theme_.accent_style().with_fg(agent_color()).with_bg(theme_.surface);
        int const   inset   = 2;
        int const   inner   = std::max(1, width - 1 - inset);

        ui::input const box{
          .text        = composer_.text(),
          .placeholder = provider_.empty() ? "Write a prompt (.note, .ai.*, .reply)…" : "Ask anything…",
          .focused     = true,
          .multiline   = true,
        };
        std::vector<styled_line> content;
        if (box.text.empty()) {
            content.push_back(detail::make_line(box.placeholder, theme_.dim().with_bg(theme_.surface)));
        } else {
            for (auto const& raw : split_newlines(box.text)) {
                content.push_back(detail::style_script_line(raw, theme_.base().with_bg(theme_.surface)));
            }
        }
        content = wrap_lines(content, inner);

        // The composer is a chat block like the ones above: an accent bar, a
        // 2-cell inset, and one blank line of padding above and below the text.
        std::vector<styled_line> out;
        detail::push_block_line(out, styled_line{}, width, surface, bar, inset);
        for (auto const& line : content) {
            detail::push_block_line(out, line, width, surface, bar, inset);
        }
        detail::push_block_line(out, styled_line{}, width, surface, bar, inset);
        return out;
    }

    std::vector<styled_line> app::script_lines(int width) const {
        std::vector<styled_line> out;
        if (script_.empty()) {
            return out;
        }
        auto lines = detail::split_script_lines(script_);
        while (!lines.empty() && lines.back().empty()) {
            lines.pop_back();
        }
        style const              panel_base = theme_.base().with_bg(theme_.panel);
        markdown_theme const     markdown   = make_markdown_theme(theme_, panel_base);
        std::vector<styled_line> rendered;
        for (auto const& raw : lines) {
            if (auto const note = detail::note_content(raw); note.has_value()) {
                // A note is one script line, even when its text spans multiple
                // lines. Collapse its whitespace and keep a single clipped row so
                // the panel previews the script instead of trailing off into the
                // tail of a long note.
                std::string preview;
                bool        pending_space = false;
                for (char const character : *note) {
                    if (std::isspace(static_cast<std::uint8_t>(character)) != 0) {
                        pending_space = true;
                        continue;
                    }
                    if (pending_space && !preview.empty()) {
                        preview += ' ';
                    }
                    pending_space  = false;
                    preview       += character;
                }
                auto note_lines = render_inline(preview, std::max(1, width - 1), markdown, panel_base);
                if (!note_lines.empty()) {
                    styled_line line = std::move(note_lines.front());
                    if (note_lines.size() > 1) {
                        line.append("…", panel_base);
                    }
                    rendered.push_back(std::move(line));
                }
            } else {
                rendered.push_back(detail::style_script_line(raw, theme_.dim().with_bg(theme_.panel)));
            }
        }
        std::size_t const max_lines = 3;
        std::size_t const start     = rendered.size() > max_lines ? rendered.size() - max_lines : 0;
        for (std::size_t index = start; index < rendered.size(); ++index) {
            out.push_back(std::move(rendered.at(index)));
        }
        return out;
    }

} // namespace dana::tui
