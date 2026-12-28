

#include "output.hpp"

#include "../../core/sanitize.hpp"
#include "../../core/strings.hpp"
#include "../../markdown/markdown.hpp"
#include "../../text.hpp"
#include "../../types.hpp"
#include "../../ui/theme.hpp"
#include "../detail/formatting.hpp"

#include <algorithm>
#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace dana::tui::detail {

    using dana::text::trim_view;

    namespace {

        bool is_numbered_line(std::string_view const line) noexcept try {
            std::size_t index = 0;
            while (index < line.size() && line.at(index) == ' ') {
                ++index;
            }
            std::size_t const digits = index;
            while (index < line.size() && std::isdigit(static_cast<std::uint8_t>(line.at(index))) != 0) {
                ++index;
            }
            return index > digits && index < line.size() && line.at(index) == ':';
        } catch (...) {
            return false;
        }

        bool is_numbered_listing(std::vector<std::string> const& raw) noexcept try {
            std::size_t numbered = 0;
            std::size_t nonblank = 0;
            for (auto const& line : raw) {
                std::string_view const trimmed = trim_view(line);
                if (trimmed.empty()) {
                    continue;
                }
                // A fenced block (`.cli` wraps arbitrary output in ```text) is
                // already Markdown; never reinterpret its body here.
                if (trimmed.starts_with("```")) {
                    return false;
                }
                ++nonblank;
                if (is_numbered_line(line)) {
                    ++numbered;
                }
            }
            return numbered >= 2 && numbered * 2 >= nonblank;
        } catch (...) {
            return false;
        }

        // A `.read` listing starts with a "Read file …" or "Read directory …"
        // line. That header is the fold target: the body folds, the surrounding
        // header stays visible.
        bool is_read_header(std::string_view const line) noexcept {
            std::string_view const trimmed = trim_view(line);
            return trimmed.starts_with("Read file ") || trimmed.starts_with("Read directory ") ||
                   trimmed.starts_with("<file ") || trimmed.starts_with("<directory ");
        }


    } // namespace

    constexpr std::size_t kOutputFoldPreview = 8;

    output_render render_numbered_listing(
      std::vector<std::string> const& raw,
      int                             width,
      markdown_theme const&           markdown,
      bool                            expanded) {
        output_render out;
        std::size_t   first       = 0;
        bool          read_header = false;
        while (first < raw.size() && !is_numbered_line(raw.at(first))) {
            if (is_read_header(raw.at(first))) {
                read_header = true;
            }
            if (!trim_view(raw.at(first)).empty()) {
                auto header = render_markdown(raw.at(first), width, markdown);
                out.lines.insert(out.lines.end(), header.begin(), header.end());
            }
            ++first;
        }
        out.header_lines       = static_cast<int>(out.lines.size());
        std::size_t body_lines = raw.size() - first;
        while (body_lines > 0 && trim_view(raw.at(first + body_lines - 1)).empty()) {
            --body_lines;
        }
        out.foldable = read_header && body_lines > kOutputFoldPreview;

        std::size_t const limit = out.foldable && !expanded ? std::min(body_lines, kOutputFoldPreview) : body_lines;
        std::string       body;
        for (std::size_t index = first; index < first + limit; ++index) {
            body += raw.at(index);
            body += '\n';
        }
        auto rendered = render_preformatted(body, width, markdown);
        out.lines.insert(out.lines.end(), rendered.begin(), rendered.end());

        if (out.foldable && !expanded) {
            out.lines.push_back(make_line("… " + std::to_string(body_lines - limit) + " more line(s) · click to expand",
                                          markdown.code_fence));
        }
        return out;
    }

    output_render
    apply_output_fold(output_render out, bool const folded, bool const expanded, markdown_theme const& markdown) {
        if (!folded || out.foldable || out.lines.empty() || out.lines.size() <= kOutputFoldPreview) {
            return out;
        }
        out.foldable     = true;
        out.header_lines = std::max(1, out.header_lines);
        if (expanded) {
            return out;
        }
        std::size_t const hidden = out.lines.size() - kOutputFoldPreview;
        out.lines.resize(kOutputFoldPreview);
        out.lines.push_back(
          make_line("… " + std::to_string(hidden) + " more line(s) · click to expand", markdown.code_fence));
        return out;
    }

    output_render render_output(
      std::string const&    text,
      int                   width,
      markdown_theme const& markdown,
      theme const&          ui_theme,
      bool                  expanded,
      bool                  plain,
      bool                  folded) {
        std::string_view const body = strip_redaction_legend(text);
        if (plain) {
            output_render out{.lines = render_preformatted(body, width, markdown)};
            return apply_output_fold(std::move(out), folded, expanded, markdown);
        }
        auto const raw = split_newlines(body);

        if (is_numbered_listing(raw)) {
            auto out = render_numbered_listing(raw, width, markdown, expanded);
            if (out.foldable) {
                return out;
            }
            return apply_output_fold(std::move(out), folded, expanded, markdown);
        }

        // Only treat the output as tabular when its first real row is
        // tab-separated (`.list`). `.cli` wraps arbitrary command output in a
        // code block, which may contain tabs but is still Markdown.
        bool first_has_tab = false;
        for (auto const& line : raw) {
            if (trim_view(line).empty()) {
                continue;
            }
            first_has_tab = line.contains('\t');
            break;
        }

        std::vector<std::pair<std::string, std::string>> rows;
        std::vector<std::string>                         footer;
        for (auto const& line : raw) {
            auto const tab = line.find('\t');
            if (tab != std::string::npos) {
                rows.emplace_back(std::string(trim_view(line.substr(0, tab))),
                                  std::string(trim_view(line.substr(tab + 1))));
            } else if (!trim_view(line).empty()) {
                footer.emplace_back(trim_view(line));
            }
        }
        if (!first_has_tab || rows.size() < 2) {
            output_render out{.lines = render_markdown(body, width, markdown)};
            return apply_output_fold(std::move(out), folded, expanded, markdown);
        }

        int name_w = 0;
        for (auto const& [name, description] : rows) {
            (void) description;
            name_w = std::max(name_w, visible_width(name));
        }
        name_w           = std::clamp(name_w, 4, std::max(4, width / 3));
        int const desc_w = std::max(1, width - name_w - 2);

        style const name_style = ui_theme.accent_style().with_attrs(attr_bold);
        style const head_style = ui_theme.accent_style().with_attrs(attr_bold);
        style const rule_style = ui_theme.dim();

        std::vector<styled_line> lines;
        styled_line              header;
        header.append(pad_to_width("Prompt", name_w) + "  ", head_style);
        header.append("Description", head_style);
        lines.push_back(std::move(header));

        styled_line rule;
        rule.append(repeat(U'─', std::max(1, width)), rule_style);
        lines.push_back(std::move(rule));

        for (auto const& [name, description] : rows) {
            auto desc_lines = wrap_lines({make_line(description, markdown.base)}, desc_w);
            if (desc_lines.empty()) {
                desc_lines.emplace_back();
            }
            for (std::size_t index = 0; index < desc_lines.size(); ++index) {
                styled_line row;
                if (index == 0) {
                    row.append(pad_to_width(clip_to_width(name, name_w), name_w) + "  ", name_style);
                } else {
                    row.append(std::string(static_cast<std::size_t>(name_w + 2), ' '), markdown.base);
                }
                for (auto const& span : desc_lines.at(index).spans) {
                    row.append(span.text, span.st);
                }
                lines.push_back(std::move(row));
            }
        }
        if (!footer.empty()) {
            lines.emplace_back();
            for (auto const& line : footer) {
                lines.push_back(make_line(line, ui_theme.dim()));
            }
        }
        output_render out{.lines = std::move(lines)};
        return apply_output_fold(std::move(out), folded, expanded, markdown);
    }

} // namespace dana::tui::detail
