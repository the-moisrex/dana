#include "../../../core/strings.hpp"
#include "../../markdown/markdown.hpp"
#include "../app.hpp"
#include "../detail/agent.hpp"
#include "../detail/chain.hpp"
#include "../detail/formatting.hpp"
#include "layout.hpp"
#include "output.hpp"

namespace dana::tui {

    namespace {

        // A smooth braille spinner for the status bar. Ten frames keep the
        // motion continuous without the visible jump of the old `|/-\`.
        constexpr std::array<std::string_view, 10> kSpinnerFrames = {"⠋", "⠙", "⠹", "⠸", "⠼", "⠴", "⠦", "⠧", "⠇", "⠏"};

    } // namespace

    std::vector<styled_line> app::transcript_lines(int width, std::vector<line_hit>* hits) const {
        std::vector<styled_line> out;
        int const                block_width = std::max(1, width);
        int const                inset       = 2;
        style const              surface     = theme_.surface_style();
        if (hits != nullptr) {
            hits->clear();
        }

        // A preview is styled with the previewed session's mode, not the live
        // one: chain sessions render their scripts verbatim, chat sessions their
        // prose as Markdown.
        bool const chain_mode = preview_active_ ? preview_provider_.empty() : provider_.empty();
        if (preview_active_) {
            styled_line header;
            header.append("Preview  ", theme_.dim());
            header.append(preview_title_.empty() ? preview_id_ : preview_title_,
                          theme_.accent_style().with_attrs(attr_bold));
            out.push_back(std::move(header));
            out.emplace_back();
            if (hits != nullptr) {
                hits->emplace_back();
                hits->emplace_back();
            }
        }

        entry_kind  previous_kind = entry_kind::info;
        bool        first_entry   = true;
        auto const& items         = preview_active_ ? preview_transcript_ : transcript_;
        for (std::size_t entry_index = 0; entry_index < items.size(); ++entry_index) {
            auto const& item        = items.at(entry_index);
            // A blank line starts each new turn (a user message) and separates a
            // reply from the message it answers, so agent output never looks like
            // part of the user's own block.
            bool const starts_turn  = item.kind == entry_kind::user;
            bool const answers_user = (item.kind == entry_kind::assistant || item.kind == entry_kind::output) &&
                                      previous_kind == entry_kind::user;
            if (!first_entry && (starts_turn || answers_user)) {
                out.emplace_back();
                if (hits != nullptr) {
                    hits->emplace_back();
                }
            }
            previous_kind                       = item.kind;
            first_entry                         = false;
            std::string const text              = dana::text::rstrip_newlines(item.text);
            std::size_t const begin             = out.size();
            bool              foldable          = false;
            std::size_t       fold_header_lines = 0;
            switch (item.kind) {
                case entry_kind::user: {
                    style const user_style = theme_.base().with_fg(theme_.user).with_bg(theme_.surface);
                    style const user_bar =
                      theme_.accent_style().with_fg(agent_color_for_name(item.agent)).with_bg(theme_.surface);
                    std::string user_text = dana::text::rstrip_newlines(item.text);
                    if (auto const note = detail::note_content(user_text); note.has_value()) {
                        user_text = *note;
                    }
                    // A chain command is a script and must stay verbatim; a bare
                    // message is prose, so format its inline Markdown.
                    std::string_view const trimmed   = dana::text::trim_view(user_text);
                    bool const             is_script = chain_mode && !trimmed.empty() && trimmed.front() == '.';
                    if (is_script) {
                        std::vector<styled_line> content;
                        for (auto const& raw : split_newlines(user_text)) {
                            content.push_back(detail::style_script_line(raw, user_style));
                        }
                        detail::push_block(out, std::move(content), block_width, surface, user_bar, inset);
                    } else {
                        int const            inner    = std::max(1, block_width - inset - 1);
                        markdown_theme const markdown = make_markdown_theme(theme_, user_style);
                        auto                 lines    = render_markdown(user_text, inner, markdown);
                        detail::push_block(
                          out,
                          std::move(lines),
                          block_width,
                          surface,
                          user_bar,
                          inset,
                          /*wrap_content=*/false);
                    }
                    break;
                }
                case entry_kind::assistant: {
                    int const            inner    = std::max(1, block_width - inset - 1);
                    markdown_theme const markdown = make_markdown_theme(theme_, theme_.base());
                    auto                 lines    = render_markdown(text, inner, markdown);
                    // Only user input is boxed; a reply is plain indented text.
                    detail::push_inset(
                      out,
                      std::move(lines),
                      block_width,
                      theme_.base(),
                      inset,
                      /*wrap_content=*/false);
                    auto const footer = detail::styled_response_footer(
                      item.agent,
                      item.model,
                      item.duration_ms,
                      item.usage,
                      item.exit_code,
                      theme_.base().with_fg(agent_color_for_name(item.agent)),
                      theme_.dim());
                    if (!footer.spans.empty()) {
                        out.emplace_back();
                        detail::push_inset(out, {std::move(footer)}, block_width, theme_.base(), inset);
                    }
                    break;
                }
                case entry_kind::output: {
                    // Margin lives outside the panel: keep two cells of page
                    // background on each side so the box does not span the whole
                    // width, and keep the original inset as inner padding.
                    int const margin                = block_width >= 8 ? 2 : 0;
                    int const box_width             = std::max(1, block_width - margin * 2);
                    int const inner                 = std::max(1, box_width - 1 - inset);
                    // Command output sits in its own padded panel so the
                    // background frames the text instead of hugging it. Rebase
                    // the palette onto the panel background so every span
                    // (tables, rules, footers, code) paints the same surface.
                    theme output_theme              = theme_;
                    output_theme.bg                 = theme_.surface;
                    output_theme.code_bg            = theme_.surface;
                    style const          output_bg  = output_theme.base();
                    style const          output_bar = output_theme.base().with_fg(agent_color_for_name(item.agent));
                    markdown_theme const markdown   = make_markdown_theme(output_theme, output_bg);
                    auto                 rendered   = detail::render_output(
                      text,
                      inner,
                      markdown,
                      output_theme,
                      item.expanded,
                      item.plain,
                      item.folded);
                    foldable = rendered.foldable;
                    // +1 for the panel's blank top padding row, so the click
                    // target still lands on the first real header line.
                    int const click_lines =
                      rendered.fold_click_lines > 0 ? rendered.fold_click_lines : rendered.header_lines;
                    fold_header_lines = static_cast<std::size_t>(click_lines) + 1;
                    std::vector<styled_line> block;
                    detail::push_block(
                      block,
                      std::move(rendered.lines),
                      box_width,
                      output_bg,
                      output_bar,
                      inset,
                      /*wrap_content=*/false,
                      "┃");
                    for (auto const& line : block) {
                        styled_line row;
                        row.append(std::string(static_cast<std::size_t>(margin), ' '), theme_.base());
                        for (auto const& span : line.spans) {
                            row.append(span.text, span.st);
                        }
                        row.append(std::string(static_cast<std::size_t>(margin), ' '), theme_.base());
                        out.push_back(std::move(row));
                    }
                    auto const footer = detail::styled_response_footer(
                      item.agent,
                      item.model,
                      item.duration_ms,
                      item.usage,
                      item.exit_code,
                      theme_.base().with_fg(agent_color_for_name(item.agent)),
                      theme_.dim());
                    if (!footer.spans.empty()) {
                        out.emplace_back();
                        detail::push_inset(out, {std::move(footer)}, block_width, theme_.base(), inset);
                    }
                    break;
                }
                case entry_kind::thought: {
                    style const thought_style = theme_.base().with_fg(theme_.thinking).with_attrs(attr_italic);
                    auto const  lines         = split_newlines(text);
                    styled_line header;
                    header.append(item.expanded ? "▾ " : "▸ ",
                                  theme_.base().with_fg(theme_.thinking).with_attrs(attr_bold));
                    header.append("thinking", theme_.base().with_fg(theme_.thinking).with_attrs(attr_bold));
                    if (!item.expanded) {
                        header.append(" · " + std::to_string(lines.size()) + (lines.size() == 1 ? " line" : " lines"),
                                      theme_.dim().with_attrs(attr_italic));
                    }
                    detail::push_inset(out, {std::move(header)}, block_width, theme_.base(), inset);
                    if (item.expanded) {
                        std::vector<styled_line> content;
                        content.reserve(lines.size());
                        for (auto const& raw : lines) {
                            content.push_back(detail::make_line(raw, thought_style));
                        }
                        detail::push_inset(out, std::move(content), block_width, theme_.base(), inset + 2);
                    }
                    foldable          = true;
                    fold_header_lines = 1;
                    break;
                }
                case entry_kind::tool: {
                    style const tool_style = theme_.base().with_fg(theme_.tool);
                    bool const  has_detail = !item.detail.empty();
                    bool const  folded     = !item.expanded;
                    styled_line line;
                    if (has_detail) {
                        line.append(item.expanded ? "▾ " : "▸ ", tool_style);
                    }
                    line.append("⚙ ", tool_style);
                    line.append(item.title.empty() ? std::string("tool") : item.title,
                                tool_style.with_attrs(attr_bold));
                    auto const footer = detail::styled_response_footer(
                      item.agent,
                      item.model,
                      item.duration_ms,
                      item.usage,
                      item.exit_code,
                      theme_.base().with_fg(agent_color_for_name(item.agent)),
                      theme_.dim());
                    bool const has_footer = !footer.spans.empty();
                    if (folded && has_footer) {
                        // Folded entries keep the command on one line: the
                        // response footer (agent, duration, exit code) replaces
                        // the bracketed status and the output stays hidden until
                        // the header is clicked.
                        line.append("  ", theme_.base());
                        for (auto const& span : footer.spans) {
                            line.append(span.text, span.st);
                        }
                    } else if (!item.status.empty()) {
                        line.append("  [" + item.status + "]", theme_.dim());
                    }
                    detail::push_inset(out, {std::move(line)}, block_width, theme_.base(), inset);
                    if (has_detail) {
                        if (item.expanded) {
                            // Only the active tool is unfolded; once it finishes
                            // the entry folds back to its header line.
                            auto const               lines = split_newlines(item.detail);
                            std::vector<styled_line> detail;
                            detail.reserve(lines.size());
                            for (auto const& raw : lines) {
                                detail.push_back(detail::make_line(raw, theme_.dim()));
                            }
                            detail::push_inset(out, std::move(detail), block_width, theme_.base(), inset + 2);
                        }
                        foldable          = true;
                        fold_header_lines = 1;
                    }
                    if (!folded && has_footer) {
                        out.emplace_back();
                        detail::push_inset(out, {std::move(footer)}, block_width, theme_.base(), inset);
                    }
                    break;
                }
                case entry_kind::error: {
                    std::vector<styled_line> content;
                    for (auto const& raw : split_newlines(text)) {
                        content.push_back(detail::make_line("✗ " + raw, theme_.base().with_fg(theme_.error)));
                    }
                    detail::push_inset(out, std::move(content), block_width, theme_.base(), inset);
                    break;
                }
                case entry_kind::info: {
                    std::vector<styled_line> content;
                    for (auto const& raw : split_newlines(text)) {
                        content.push_back(detail::make_line(raw, theme_.dim()));
                    }
                    detail::push_inset(out, std::move(content), block_width, theme_.base(), inset);
                    break;
                }
            }
            if (hits != nullptr) {
                bool const        can_fold   = foldable && !preview_active_;
                std::size_t const header_end = begin + fold_header_lines;
                hits->reserve(hits->size() + (out.size() - begin));
                for (std::size_t line = begin; line < out.size(); ++line) {
                    hits->push_back(
                      line_hit{.entry = static_cast<int>(entry_index), .fold_header = can_fold && line < header_end});
                }
            }
        }
        return out;
    }

} // namespace dana::tui
