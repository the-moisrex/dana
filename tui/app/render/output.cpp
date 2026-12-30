

#include "output.hpp"

#include "../../core/sanitize.hpp"
#include "../../core/strings.hpp"
#include "../../markdown/markdown.hpp"
#include "../../syntax/highlight.hpp"
#include "../../syntax/language.hpp"
#include "../../text.hpp"
#include "../../types.hpp"
#include "../../ui/theme.hpp"
#include "../detail/formatting.hpp"

#include <algorithm>
#include <cctype>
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

        constexpr std::string_view kReadFilePrefix = "Read file ";
        constexpr std::string_view kFileTagPrefix  = "<file ";

        struct read_file_header {
            std::string path;
            std::string range;
            bool        valid = false;
        };

        std::string escape_attribute(std::string_view const value) {
            std::string out;
            out.reserve(value.size());
            for (char const c : value) {
                switch (c) {
                    case '&': out += "&amp;"; break;
                    case '"': out += "&quot;"; break;
                    case '<': out += "&lt;"; break;
                    case '>': out += "&gt;"; break;
                    default: out += c; break;
                }
            }
            return out;
        }

        read_file_header parse_read_file_header(std::string_view const line) {
            read_file_header result;
            auto const       trimmed = trim_view(line);
            if (!trimmed.starts_with(kReadFilePrefix)) {
                return result;
            }
            auto const rest  = trimmed.substr(kReadFilePrefix.size());
            auto const comma = rest.find(',');
            auto const path  = trim_view(comma == std::string_view::npos ? rest : rest.substr(0, comma));
            result.path      = std::string(path);
            if (result.path.empty()) {
                return result;
            }
            result.valid = true;
            if (comma == std::string_view::npos) {
                return result;
            }
            auto const tail = trim_view(rest.substr(comma + 1));
            if (tail.starts_with("lines ")) {
                auto const value = tail.substr(6);
                auto const space = value.find(' ');
                result.range     = std::string(value.substr(0, space));
            } else if (tail.starts_with("0 lines")) {
                result.range = "0";
            }
            return result;
        }

        std::string file_tag_with_lines(std::string_view const tag_line, read_file_header const& header) {
            std::string tag(trim_view(tag_line));
            if (header.range.empty() || tag.find(" lines=") != std::string::npos) {
                return tag;
            }
            if (tag.ends_with('>')) {
                tag.insert(tag.size() - 1, " lines=\"" + header.range + "\"");
            }
            return tag;
        }

        std::string synthesized_file_tag(read_file_header const& header) {
            std::string tag = "<file name=\"" + escape_attribute(header.path) + "\"";
            if (!header.range.empty()) {
                tag += " lines=\"" + header.range + "\"";
            }
            tag += '>';
            return tag;
        }

        std::string read_listing_language(std::vector<std::string> const& raw) {
            for (auto const& line : raw) {
                auto const trimmed = trim_view(line);
                if (trimmed.starts_with(kReadFilePrefix)) {
                    auto const header = parse_read_file_header(trimmed);
                    if (header.valid) {
                        return syntax::language_for_path(header.path);
                    }
                } else if (trimmed.starts_with(kFileTagPrefix)) {
                    auto const name_pos = trimmed.find("name=\"");
                    if (name_pos == std::string_view::npos) {
                        continue;
                    }
                    auto const begin = name_pos + 6;
                    auto const end   = trimmed.find('"', begin);
                    if (end == std::string_view::npos) {
                        continue;
                    }
                    return syntax::language_for_path(trimmed.substr(begin, end - begin));
                }
            }
            return {};
        }

        struct numbered_line {
            std::string_view prefix;
            std::string_view code;
        };

        numbered_line split_numbered(std::string_view line) noexcept {
            auto const colon = line.find(':');
            if (colon == std::string_view::npos) {
                return numbered_line{.prefix = {}, .code = line};
            }
            std::size_t digits = 0;
            for (std::size_t index = 0; index < colon; ++index) {
                char const character = line.at(index);
                if (character == ' ') {
                    continue;
                }
                if (std::isdigit(static_cast<unsigned char>(character)) != 0) {
                    ++digits;
                    continue;
                }
                return numbered_line{.prefix = {}, .code = line};
            }
            if (digits == 0) {
                return numbered_line{.prefix = {}, .code = line};
            }
            auto prefix = line.substr(0, colon + 1);
            auto code   = line.substr(colon + 1);
            if (!code.empty() && code.front() == ' ') {
                prefix = line.substr(0, colon + 2);
                code.remove_prefix(1);
            }
            return numbered_line{.prefix = prefix, .code = code};
        }

        void push_wrapped_numbered(
          std::vector<styled_line>& out,
          styled_line const&        content,
          int                       prefix_width,
          int                       width,
          markdown_theme const&     md_theme) {
            struct cell {
                char32_t codepoint = U' ';
                style    st{};
                int      w = 1;
            };

            std::vector<cell> cells;
            for (auto const& span : content.spans) {
                for (char32_t const codepoint : decode_utf8(span.text)) {
                    cells.push_back(cell{.codepoint = codepoint, .st = span.st, .w = codepoint_width(codepoint)});
                }
            }
            std::vector<cell> row;
            int               column = 0;
            bool              first  = true;
            auto const        flush  = [&] {
                styled_line line;
                if (!first) {
                    line.append(std::string(static_cast<std::size_t>(prefix_width), ' '), md_theme.code_fence);
                }
                for (auto const& item : row) {
                    line.append(encode_utf8(item.codepoint), item.st);
                }
                int const used = line.width();
                if (used < width) {
                    line.append(std::string(static_cast<std::size_t>(width - used), ' '), md_theme.code_block);
                }
                out.push_back(std::move(line));
                row.clear();
                column = 0;
                first  = false;
            };
            for (auto const& item : cells) {
                int const available = first ? width : std::max(1, width - prefix_width);
                if (column + item.w > available && column > 0) {
                    flush();
                }
                row.push_back(item);
                column += item.w;
            }
            flush();
        }

        std::vector<styled_line> render_numbered_body(
          std::vector<std::string> const& raw,
          std::size_t                     first,
          std::size_t                     limit,
          int                             width,
          markdown_theme const&           md_theme,
          std::string_view                language) {
            std::vector<numbered_line> lines;
            lines.reserve(limit);
            std::string body;
            bool        first_line = true;
            for (std::size_t index = first; index < first + limit; ++index) {
                auto const item = split_numbered(raw.at(index));
                if (!first_line) {
                    body += '\n';
                }
                first_line  = false;
                body       += item.code;
                lines.push_back(item);
            }
            auto const               spans      = syntax::highlight(language, body);
            std::size_t              span_index = 0;
            std::size_t              line_begin = 0;
            std::vector<styled_line> out;
            for (auto const& item : lines) {
                styled_line line;
                int const   prefix_width = visible_width(item.prefix);
                line.append(item.prefix, md_theme.code_fence);
                std::size_t const line_end = line_begin + item.code.size();
                while (span_index < spans.size() && spans.at(span_index).end <= line_begin) {
                    ++span_index;
                }
                std::size_t cursor = 0;
                std::size_t index  = span_index;
                while (index < spans.size() && spans.at(index).begin < line_end) {
                    auto const&       span        = spans.at(index);
                    std::size_t const local_begin = std::max(span.begin, line_begin) - line_begin;
                    std::size_t const local_end   = std::min(span.end, line_end) - line_begin;
                    if (local_begin > cursor) {
                        line.append(item.code.substr(cursor, local_begin - cursor), md_theme.code_block);
                    }
                    if (local_end > local_begin) {
                        line.append(item.code.substr(local_begin, local_end - local_begin),
                                    md_theme.syntax.for_kind(span.kind));
                    }
                    cursor = std::max(cursor, local_end);
                    if (span.end <= line_end) {
                        ++index;
                    } else {
                        break;
                    }
                }
                if (cursor < item.code.size()) {
                    line.append(item.code.substr(cursor), md_theme.code_block);
                }
                span_index = index;
                push_wrapped_numbered(out, line, prefix_width, std::max(1, width), md_theme);
                line_begin = line_end + 1;
            }
            return out;
        }

    } // namespace

    namespace {

        constexpr std::size_t kOutputFoldPreview = 8;

        output_render render_numbered_listing(
          std::vector<std::string> const& raw,
          int                             width,
          markdown_theme const&           markdown,
          bool                            expanded) {
            output_render out;
            std::size_t   first = 0;
            while (first < raw.size() && !is_numbered_line(raw.at(first))) {
                ++first;
            }
            bool             read_header = false;
            std::size_t      tag_index   = raw.size();
            std::size_t      read_index  = raw.size();
            read_file_header read_file;
            for (std::size_t index = 0; index < first; ++index) {
                auto const trimmed = trim_view(raw.at(index));
                if (trimmed.starts_with("Read file ") || trimmed.starts_with("Read directory ") ||
                    trimmed.starts_with("<file ") || trimmed.starts_with("<directory "))
                {
                    read_header = true;
                }
                if (tag_index == raw.size() && trimmed.starts_with(kFileTagPrefix) && trimmed.ends_with('>')) {
                    tag_index = index;
                }
                if (read_index == raw.size() && trimmed.starts_with(kReadFilePrefix)) {
                    read_index = index;
                    read_file  = parse_read_file_header(raw.at(index));
                }
            }
            bool const merge_read = read_file.valid && tag_index != raw.size() && read_index != raw.size();
            bool const synthesize = read_file.valid && tag_index == raw.size() && read_index != raw.size();
            for (std::size_t index = 0; index < first; ++index) {
                if (merge_read && index == read_index) {
                    continue;
                }
                if (trim_view(raw.at(index)).empty()) {
                    continue;
                }
                std::string header_text = raw.at(index);
                if (merge_read && index == tag_index) {
                    header_text = file_tag_with_lines(raw.at(index), read_file);
                } else if (synthesize && index == read_index) {
                    header_text = synthesized_file_tag(read_file);
                }
                auto header = render_markdown(header_text, width, markdown);
                out.lines.insert(out.lines.end(), header.begin(), header.end());
            }
            out.header_lines       = static_cast<int>(out.lines.size());
            std::size_t body_lines = raw.size() - first;
            while (body_lines > 0 && trim_view(raw.at(first + body_lines - 1)).empty()) {
                --body_lines;
            }
            out.foldable = read_header && body_lines > kOutputFoldPreview;

            std::size_t const limit = out.foldable && !expanded ? std::min(body_lines, kOutputFoldPreview) : body_lines;
            auto const        language = read_listing_language(raw);
            auto              rendered = render_numbered_body(raw, first, limit, width, markdown, language);
            out.lines.insert(out.lines.end(), rendered.begin(), rendered.end());

            if (out.foldable && !expanded) {
                out.lines.push_back(
                  make_line("… " + std::to_string(body_lines - limit) + " more line(s) · click to expand",
                            markdown.code_fence));
            }
            out.fold_click_lines = out.foldable && !expanded ? static_cast<int>(out.lines.size()) : out.header_lines;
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
                out.fold_click_lines = out.header_lines;
                return out;
            }
            std::size_t const hidden = out.lines.size() - kOutputFoldPreview;
            out.lines.resize(kOutputFoldPreview);
            out.lines.push_back(
              make_line("… " + std::to_string(hidden) + " more line(s) · click to expand", markdown.code_fence));
            out.fold_click_lines = static_cast<int>(out.lines.size());
            return out;
        }

    } // namespace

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

        std::vector<std::vector<std::string>> rows;
        std::vector<std::string>              footer;
        for (auto const& line : raw) {
            if (line.contains('\t')) {
                std::vector<std::string> cells;
                std::string_view         rest = line;
                while (true) {
                    auto const tab = rest.find('\t');
                    if (tab == std::string_view::npos) {
                        cells.emplace_back(trim_view(rest));
                        break;
                    }
                    cells.emplace_back(trim_view(rest.substr(0, tab)));
                    rest = rest.substr(tab + 1);
                }
                rows.push_back(std::move(cells));
            } else if (!trim_view(line).empty()) {
                footer.emplace_back(trim_view(line));
            }
        }
        if (!first_has_tab || rows.size() < 2 || rows.front().empty()) {
            output_render out{.lines = render_markdown(body, width, markdown)};
            return apply_output_fold(std::move(out), folded, expanded, markdown);
        }

        auto const&          header = rows.front();
        std::size_t const    cols   = header.size();
        std::vector<int>     widths(cols, 0);
        for (std::size_t col = 0; col + 1 < cols; ++col) {
            int natural = visible_width(header.at(col));
            for (std::size_t row = 1; row < rows.size(); ++row) {
                if (col < rows.at(row).size()) {
                    natural = std::max(natural, visible_width(rows.at(row).at(col)));
                }
            }
            int const cap = cols == 2 ? std::max(4, width / 3) : std::max(4, width / static_cast<int>(cols * 2));
            widths[col]   = std::clamp(natural, 4, cap);
        }
        int fixed = 0;
        for (std::size_t col = 0; col + 1 < cols; ++col) {
            fixed += widths.at(col) + 2;
        }
        int const last_w = std::max(1, width - fixed);

        style const name_style = ui_theme.accent_style().with_attrs(attr_bold);
        style const head_style = ui_theme.accent_style().with_attrs(attr_bold);
        style const rule_style = ui_theme.dim();

        std::vector<styled_line> lines;
        styled_line              head;
        for (std::size_t col = 0; col < cols; ++col) {
            if (col != 0) {
                head.append("  ", head_style);
            }
            if (col + 1 < cols) {
                head.append(pad_to_width(clip_to_width(header.at(col), widths.at(col)), widths.at(col)), head_style);
            } else {
                head.append(header.at(col), head_style);
            }
        }
        lines.push_back(std::move(head));

        styled_line rule;
        rule.append(repeat(U'─', std::max(1, width)), rule_style);
        lines.push_back(std::move(rule));

        for (std::size_t row_index = 1; row_index < rows.size(); ++row_index) {
            auto const& row = rows.at(row_index);
            auto const  cell_at = [&](std::size_t col) -> std::string_view {
                return col < row.size() ? std::string_view(row.at(col)) : std::string_view{};
            };
            auto desc_lines = wrap_lines({make_line(cell_at(cols - 1), markdown.base)}, last_w);
            if (desc_lines.empty()) {
                desc_lines.emplace_back();
            }
            for (std::size_t index = 0; index < desc_lines.size(); ++index) {
                styled_line line;
                for (std::size_t col = 0; col + 1 < cols; ++col) {
                    if (index == 0) {
                        line.append(pad_to_width(clip_to_width(std::string(cell_at(col)), widths.at(col)), widths.at(col)) +
                                      "  ",
                                    col == 0 ? name_style : markdown.base);
                    } else {
                        line.append(std::string(static_cast<std::size_t>(widths.at(col) + 2), ' '), markdown.base);
                    }
                }
                for (auto const& span : desc_lines.at(index).spans) {
                    line.append(span.text, span.st);
                }
                lines.push_back(std::move(line));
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
