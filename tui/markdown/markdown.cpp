#include "markdown.hpp"

#include "../../syntax/highlight.hpp"
#include "../../syntax/language.hpp"
#include "../ui/theme.hpp"
#include "core/strings.hpp"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace dana::tui {

    namespace {

        using text::is_hspace;
        using text::lstrip_view;
        using text::rstrip_view;
        using text::trim_view;

        bool is_blank(std::string_view const text) noexcept {
            return text.find_first_not_of(" \t\r") == std::string_view::npos;
        }

        // Leading indentation in display columns (a tab counts as four).
        int leading_columns(std::string_view text, std::size_t& offset) {
            offset     = 0;
            int column = 0;
            while (offset < text.size()) {
                if (text[offset] == ' ') {
                    ++offset;
                    ++column;
                } else if (text[offset] == '\t') {
                    ++offset;
                    column += 4;
                } else {
                    break;
                }
            }
            return column;
        }

        std::string spaces(int count) {
            return std::string(static_cast<std::size_t>(std::max(0, count)), ' ');
        }

        std::string repeat(char32_t codepoint, int count) {
            std::string const unit = encode_utf8(codepoint);
            std::string       out;
            for (int index = 0; index < count; ++index) {
                out += unit;
            }
            return out;
        }

        // ---- block detection -------------------------------------------------

        bool parse_fence(std::string_view line, std::string_view& info) {
            auto const trimmed = lstrip_view(line);
            if (trimmed.size() >= 3 && (trimmed.starts_with("```") || trimmed.starts_with("~~~"))) {
                info = trim_view(trimmed.substr(3));
                return true;
            }
            return false;
        }

        struct file_tag_info {
            std::string_view name;
            std::string_view lines;
            bool             valid = false;
        };

        bool parse_file_tag_line(std::string_view line, file_tag_info& info) {
            auto const trimmed = trim_view(line);
            bool const is_file = trimmed.starts_with("<file ");
            bool const is_dir  = trimmed.starts_with("<directory ");
            if ((!is_file && !is_dir) || !trimmed.ends_with('>')) {
                return false;
            }
            std::size_t const prefix = is_file ? 6 : 11;
            auto const        attrs  = trimmed.substr(prefix, trimmed.size() - prefix - 1);
            std::size_t       index  = 0;
            while (index < attrs.size()) {
                while (index < attrs.size() && is_hspace(attrs[index])) {
                    ++index;
                }
                if (index >= attrs.size()) {
                    break;
                }
                auto const key_start = index;
                while (index < attrs.size() && attrs[index] != '=' && !is_hspace(attrs[index])) {
                    ++index;
                }
                auto const key = attrs.substr(key_start, index - key_start);
                while (index < attrs.size() && is_hspace(attrs[index])) {
                    ++index;
                }
                if (index >= attrs.size() || attrs[index] != '=') {
                    continue;
                }
                ++index;
                while (index < attrs.size() && is_hspace(attrs[index])) {
                    ++index;
                }
                if (index >= attrs.size()) {
                    break;
                }
                std::string_view value;
                if (attrs[index] == '"' || attrs[index] == '\'') {
                    char const quote = attrs[index];
                    ++index;
                    auto const value_start = index;
                    while (index < attrs.size() && attrs[index] != quote) {
                        ++index;
                    }
                    value = attrs.substr(value_start, index - value_start);
                    if (index < attrs.size()) {
                        ++index;
                    }
                } else {
                    auto const value_start = index;
                    while (index < attrs.size() && !is_hspace(attrs[index])) {
                        ++index;
                    }
                    value = attrs.substr(value_start, index - value_start);
                }
                if (key == "name") {
                    info.name = value;
                } else if (key == "lines") {
                    info.lines = value;
                }
            }
            info.valid = !info.name.empty();
            return info.valid;
        }

        bool is_file_close_line(std::string_view line) {
            auto const trimmed = trim_view(line);
            return trimmed == "</file>" || trimmed == "</directory>";
        }

        bool is_file_metadata_line(std::string_view line) {
            return trim_view(line).starts_with("File: ");
        }

        bool is_rule(std::string_view line) {
            auto const trimmed = trim_view(line);
            if (trimmed.size() < 3) {
                return false;
            }
            char const marker = trimmed.front();
            if (marker != '-' && marker != '*' && marker != '_') {
                return false;
            }
            int count = 0;
            for (char const c : trimmed) {
                if (c == marker) {
                    ++count;
                } else if (!is_hspace(c)) {
                    return false;
                }
            }
            return count >= 3;
        }

        // A setext underline: `===` for an h1, `---` for an h2.
        int setext_level(std::string_view line) {
            auto const trimmed = rstrip_view(line);
            if (trimmed.size() < 3) {
                return 0;
            }
            char const marker = trimmed.front();
            if (marker != '=' && marker != '-') {
                return 0;
            }
            for (char const c : trimmed) {
                if (c != marker) {
                    return 0;
                }
            }
            return marker == '=' ? 1 : 2;
        }

        int heading_level(std::string_view line) {
            auto const  trimmed = lstrip_view(line);
            std::size_t level   = 0;
            while (level < trimmed.size() && trimmed[level] == '#') {
                ++level;
            }
            if (level == 0 || level > 6) {
                return 0;
            }
            if (level < trimmed.size() && trimmed[level] != ' ') {
                return 0;
            }
            return static_cast<int>(level);
        }

        bool is_quote_line(std::string_view line) {
            auto const trimmed = lstrip_view(line);
            return !trimmed.empty() && trimmed.front() == '>';
        }

        std::string_view strip_quote(std::string_view line, int& depth) {
            auto trimmed = lstrip_view(line);
            depth        = 0;
            while (!trimmed.empty() && trimmed.front() == '>') {
                ++depth;
                trimmed.remove_prefix(1);
                if (!trimmed.empty() && trimmed.front() == ' ') {
                    trimmed.remove_prefix(1);
                }
            }
            return trimmed;
        }

        struct list_item {
            bool             ordered = false;
            int              number  = 0;
            bool             task    = false;
            bool             checked = false;
            int              indent  = 0;
            std::string_view content;
        };

        std::optional<list_item> parse_list(std::string_view line) {
            std::size_t offset = 0;
            int const   indent = leading_columns(line, offset);
            auto const  text   = line.substr(offset);

            if (text.size() >= 2 && (text[0] == '-' || text[0] == '*' || text[0] == '+') && is_hspace(text[1])) {
                list_item item;
                item.indent  = indent;
                item.content = lstrip_view(text.substr(2));
                if (item.content.starts_with("[ ] ")) {
                    item.task    = true;
                    item.checked = false;
                    item.content = item.content.substr(4);
                } else if (item.content.starts_with("[x] ") || item.content.starts_with("[X] ")) {
                    item.task    = true;
                    item.checked = true;
                    item.content = item.content.substr(4);
                }
                return item;
            }

            std::size_t digits = 0;
            while (digits < text.size() && std::isdigit(static_cast<std::uint8_t>(text[digits])) != 0) {
                ++digits;
            }
            if (digits > 0 && digits < text.size() && (text[digits] == '.' || text[digits] == ')') &&
                digits + 1 < text.size() && is_hspace(text[digits + 1]))
            {
                list_item item;
                item.ordered = true;
                item.indent  = indent;
                for (std::size_t index = 0; index < digits; ++index) {
                    item.number = item.number * 10 + (text[index] - '0');
                }
                item.content = lstrip_view(text.substr(digits + 2));
                return item;
            }
            return std::nullopt;
        }

        bool has_pipe(std::string_view line) {
            return line.contains('|');
        }

        bool ends_with_unescaped_pipe(std::string_view text) {
            if (text.empty() || text.back() != '|') {
                return false;
            }
            std::size_t backslashes = 0;
            for (std::size_t index = text.size() - 1; index > 0 && text[index - 1] == '\\'; --index) {
                ++backslashes;
            }
            return backslashes % 2 == 0;
        }

        // Split a table row on unescaped pipes that are not inside a code span.
        // Escaped pipes (`\|`) become literal pipes in the cell text.
        std::vector<std::string> split_row(std::string_view line) {
            auto trimmed = trim_view(line);
            if (!trimmed.empty() && trimmed.front() == '|') {
                trimmed.remove_prefix(1);
            }
            if (ends_with_unescaped_pipe(trimmed)) {
                trimmed.remove_suffix(1);
            }
            std::vector<std::string> cells;
            std::string              current;
            bool                     in_code = false;
            for (std::size_t index = 0; index < trimmed.size(); ++index) {
                char const c = trimmed[index];
                if (c == '\\' && index + 1 < trimmed.size()) {
                    if (trimmed[index + 1] == '|') {
                        current += '|';
                    } else {
                        current += c;
                        current += trimmed[index + 1];
                    }
                    ++index;
                    continue;
                }
                if (c == '`') {
                    in_code  = !in_code;
                    current += c;
                    continue;
                }
                if (c == '|' && !in_code) {
                    cells.emplace_back(trim_view(current));
                    current.clear();
                    continue;
                }
                current += c;
            }
            cells.emplace_back(trim_view(current));
            return cells;
        }

        bool is_table_separator(std::string_view line) {
            if (!line.contains('|')) {
                return false;
            }
            auto const cells = split_row(line);
            if (cells.empty()) {
                return false;
            }
            for (auto const& cell : cells) {
                auto const trimmed = trim_view(cell);
                if (trimmed.empty()) {
                    return false;
                }
                bool saw_dash = false;
                for (char const c : trimmed) {
                    if (c == '-') {
                        saw_dash = true;
                    } else if (c != ':') {
                        return false;
                    }
                }
                if (!saw_dash) {
                    return false;
                }
            }
            return true;
        }

        enum struct [[nodiscard]] align : std::uint8_t {
            left,
            center,
            right,
        };

        align cell_align(std::string_view cell) {
            auto const trimmed = trim_view(cell);
            bool const left    = !trimmed.empty() && trimmed.front() == ':';
            bool const right   = !trimmed.empty() && trimmed.back() == ':';
            if (left && right) {
                return align::center;
            }
            if (right) {
                return align::right;
            }
            return align::left;
        }

        bool is_block_start(std::vector<std::string> const& lines, std::size_t index) {
            auto const       line = std::string_view(lines[index]);
            std::string_view info;
            file_tag_info    tag;
            if (parse_fence(line, info) || heading_level(line) > 0 || is_rule(line) || is_quote_line(line) ||
                parse_list(line).has_value() || parse_file_tag_line(line, tag) || is_file_close_line(line))
            {
                return true;
            }
            return has_pipe(line) && index + 1 < lines.size() && is_table_separator(lines[index + 1]);
        }

        // ---- inline ----------------------------------------------------------

        std::string lowercase(std::string_view text) {
            std::string out;
            out.reserve(text.size());
            for (char const c : text) {
                out += static_cast<char>(std::tolower(static_cast<std::uint8_t>(c)));
            }
            return out;
        }

        // Parse `<badge color="success">label</badge>`. Returns the badge style
        // and advances `index` past the closing tag; leaves `index` untouched
        // when the markup is malformed so it is rendered literally.
        std::optional<style>
        parse_badge(std::string_view text, std::size_t& index, markdown_theme const& md, std::string_view& label) {
            if (!text.substr(index).starts_with("<badge")) {
                return std::nullopt;
            }
            std::size_t const name_end = index + 6;
            if (name_end >= text.size() || (text[name_end] != '>' && !is_hspace(text[name_end]))) {
                return std::nullopt;
            }
            auto const open_close = text.find('>', name_end);
            if (open_close == std::string_view::npos) {
                return std::nullopt;
            }
            auto const close = text.find("</badge>", open_close + 1);
            if (close == std::string_view::npos) {
                return std::nullopt;
            }

            std::string_view color_name;
            std::string_view attrs = trim_view(text.substr(name_end, open_close - name_end));
            while (!attrs.empty()) {
                auto const space = attrs.find_first_of(" \t\r\n");
                auto const token = attrs.substr(0, space);
                attrs = space == std::string_view::npos ? std::string_view{} : trim_view(attrs.substr(space));
                if (token.starts_with("color=")) {
                    auto value = token.substr(6);
                    if (value.size() >= 2 && ((value.front() == '"' && value.back() == '"') ||
                                              (value.front() == '\'' && value.back() == '\'')))
                    {
                        value.remove_prefix(1);
                        value.remove_suffix(1);
                    }
                    color_name = value;
                }
            }

            label = trim_view(text.substr(open_close + 1, close - open_close - 1));
            index = close + 8;

            auto const name = lowercase(color_name);
            if (name.empty() || name == "info" || name == "blue" || name == "accent" || name == "primary") {
                return md.badge_info;
            }
            if (name == "success" || name == "ok" || name == "green") {
                return md.badge_success;
            }
            if (name == "error" || name == "danger" || name == "red" || name == "fail" || name == "failure") {
                return md.badge_error;
            }
            if (name == "warning" || name == "warn" || name == "yellow") {
                return md.badge_warning;
            }
            if (name == "tool" || name == "orange") {
                return md.badge_tool;
            }
            return md.badge_neutral;
        }

        void append_inline(std::string_view text, markdown_theme const& md, style const& base, styled_line& out) {
            std::string buffer;
            auto const  flush = [&] {
                if (!buffer.empty()) {
                    out.append(buffer, base);
                    buffer.clear();
                }
            };

            std::size_t index = 0;
            while (index < text.size()) {
                char const current = text[index];
                if (current == '\\' && index + 1 < text.size()) {
                    buffer += text[index + 1];
                    index  += 2;
                    continue;
                }
                if (current == '`') {
                    auto const close = text.find('`', index + 1);
                    if (close != std::string_view::npos) {
                        flush();
                        out.append(text.substr(index + 1, close - index - 1), md.code);
                        index = close + 1;
                        continue;
                    }
                }
                if (current == '!' && index + 1 < text.size() && text[index + 1] == '[') {
                    auto const label_close = text.find(']', index + 2);
                    if (label_close != std::string_view::npos && label_close + 1 < text.size() &&
                        text[label_close + 1] == '(')
                    {
                        auto const url_close = text.find(')', label_close + 2);
                        if (url_close != std::string_view::npos) {
                            flush();
                            auto const label = text.substr(index + 2, label_close - index - 2);
                            auto const url   = text.substr(label_close + 2, url_close - label_close - 2);
                            out.append(label.empty() ? std::string_view{"image"} : label, md.link);
                            if (!url.empty()) {
                                out.append(" (", md.link_url);
                                out.append(url, md.link_url);
                                out.append(")", md.link_url);
                            }
                            index = url_close + 1;
                            continue;
                        }
                    }
                }
                if (current == '[') {
                    auto const label_close = text.find(']', index + 1);
                    if (label_close != std::string_view::npos && label_close + 1 < text.size() &&
                        text[label_close + 1] == '(')
                    {
                        auto const url_close = text.find(')', label_close + 2);
                        if (url_close != std::string_view::npos) {
                            flush();
                            auto const label = text.substr(index + 1, label_close - index - 1);
                            auto const url   = text.substr(label_close + 2, url_close - label_close - 2);
                            out.append(label, md.link);
                            if (!url.empty() && url != label) {
                                out.append(" (", md.link_url);
                                out.append(url, md.link_url);
                                out.append(")", md.link_url);
                            }
                            index = url_close + 1;
                            continue;
                        }
                    }
                }
                if (current == '<') {
                    std::string_view label;
                    if (auto const badge = parse_badge(text, index, md, label); badge.has_value()) {
                        flush();
                        out.append(" ", *badge);
                        out.append(label, *badge);
                        out.append(" ", *badge);
                        continue;
                    }
                    auto const close = text.find('>', index + 1);
                    if (close != std::string_view::npos) {
                        auto const inner = text.substr(index + 1, close - index - 1);
                        if (
                          inner.starts_with("http://") || inner.starts_with("https://") || inner.starts_with("mailto:"))
                        {
                            flush();
                            out.append(inner, md.link);
                            index = close + 1;
                            continue;
                        }
                    }
                }
                if (text.substr(index).starts_with("**")) {
                    auto const close = text.find("**", index + 2);
                    if (close != std::string_view::npos) {
                        flush();
                        out.append(text.substr(index + 2, close - index - 2), base.with_attrs(attr_bold));
                        index = close + 2;
                        continue;
                    }
                }
                if (text.substr(index).starts_with("__")) {
                    auto const close = text.find("__", index + 2);
                    if (close != std::string_view::npos) {
                        flush();
                        out.append(text.substr(index + 2, close - index - 2), base.with_attrs(attr_bold));
                        index = close + 2;
                        continue;
                    }
                }
                if (text.substr(index).starts_with("~~")) {
                    auto const close = text.find("~~", index + 2);
                    if (close != std::string_view::npos) {
                        flush();
                        out.append(text.substr(index + 2, close - index - 2), base.with_attrs(attr_strike));
                        index = close + 2;
                        continue;
                    }
                }
                if (current == '*') {
                    auto const close = text.find('*', index + 1);
                    if (close != std::string_view::npos && close > index + 1 && text[index + 1] != ' ') {
                        flush();
                        out.append(text.substr(index + 1, close - index - 1), base.with_attrs(attr_italic));
                        index = close + 1;
                        continue;
                    }
                }
                if (current == '_') {
                    bool const left_ok = index == 0 || std::isalnum(static_cast<std::uint8_t>(text[index - 1])) == 0;
                    auto const close   = text.find('_', index + 1);
                    if (left_ok && close != std::string_view::npos && close > index + 1 &&
                        (close + 1 >= text.size() || std::isalnum(static_cast<std::uint8_t>(text[close + 1])) == 0))
                    {
                        flush();
                        out.append(text.substr(index + 1, close - index - 1), base.with_attrs(attr_italic));
                        index = close + 1;
                        continue;
                    }
                }
                buffer += current;
                ++index;
            }
            flush();
        }

        // ---- block painters --------------------------------------------------

        void push_wrapped(
          std::vector<styled_line>& out,
          styled_line const&        content,
          int                       width,
          styled_line const&        first_prefix,
          styled_line const&        continuation_prefix) {
            int const prefix_width = first_prefix.width();
            int const available    = std::max(1, width - prefix_width);
            auto      wrapped      = wrap_lines({content}, available);
            for (std::size_t index = 0; index < wrapped.size(); ++index) {
                styled_line row;
                auto const& prefix = index == 0 ? first_prefix : continuation_prefix;
                for (auto const& span : prefix.spans) {
                    row.append(span.text, span.st);
                }
                for (auto const& span : wrapped[index].spans) {
                    row.append(span.text, span.st);
                }
                out.push_back(std::move(row));
            }
        }

        void push_rule(std::vector<styled_line>& out, int width, markdown_theme const& md) {
            styled_line row;
            row.append(repeat(U'─', std::max(1, width)), md.rule);
            out.push_back(std::move(row));
        }

        void push_fence(std::vector<styled_line>& out, std::string_view info, int width, markdown_theme const& md) {
            std::string text;
            if (info.empty()) {
                text = repeat(U'─', std::max(1, width));
            } else {
                std::string head  = "─ ";
                head             += info;
                head             += ' ';
                int const used    = visible_width(head);
                int const fill    = std::max(0, width - used);
                text              = head + repeat(U'─', fill);
            }
            styled_line row;
            row.append(text, md.code_fence);
            out.push_back(std::move(row));
        }

        void
        push_file_header(std::vector<styled_line>& out, file_tag_info const& tag, int width, markdown_theme const& md) {
            styled_line row;
            row.append(tag.name, md.heading[2]);
            if (!tag.lines.empty()) {
                row.append(" (lines ", md.code_fence);
                row.append(tag.lines, md.code_fence);
                row.append(")", md.code_fence);
            }
            auto wrapped = wrap_lines({row}, width);
            for (auto& line : wrapped) {
                out.push_back(std::move(line));
            }
        }

        struct code_cell {
            char32_t codepoint = U' ';
            style    st{};
            int      w = 1;
        };

        void push_code_cells(
          std::vector<styled_line>&     out,
          std::vector<code_cell> const& cells,
          int                           width,
          style const&                  base,
          bool                          pad_left) {
            int const              inner = std::max(1, width - (pad_left ? 2 : 0));
            std::vector<code_cell> row;
            int                    column = 0;
            auto const             flush  = [&] {
                styled_line line;
                if (pad_left) {
                    line.append(" ", base);
                }
                for (auto const& cell : row) {
                    line.append(encode_utf8(cell.codepoint), cell.st);
                }
                int const used = (pad_left ? 1 : 0) + column;
                if (used < width) {
                    line.append(spaces(width - used), base);
                }
                out.push_back(std::move(line));
                row.clear();
                column = 0;
            };
            for (auto const& cell : cells) {
                if (column + cell.w > inner && column > 0) {
                    flush();
                }
                row.push_back(cell);
                column += cell.w;
            }
            flush();
        }

        void push_styled_code_line(
          std::vector<styled_line>& out,
          styled_line const&        content,
          int                       width,
          style const&              base,
          bool                      pad_left) {
            std::vector<code_cell> cells;
            for (auto const& span : content.spans) {
                for (char32_t const codepoint : decode_utf8(span.text)) {
                    cells.push_back(code_cell{.codepoint = codepoint, .st = span.st, .w = codepoint_width(codepoint)});
                }
            }
            push_code_cells(out, cells, width, base, pad_left);
        }

        styled_line styled_code_line(
          std::string_view                           raw,
          std::size_t                                line_begin,
          std::vector<syntax::highlight_span> const& spans,
          std::size_t&                               span_index,
          markdown_theme const&                      md_theme) {
            styled_line       line;
            std::size_t const line_end = line_begin + raw.size();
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
                    line.append(raw.substr(cursor, local_begin - cursor), md_theme.code_block);
                }
                if (local_end > local_begin) {
                    line.append(raw.substr(local_begin, local_end - local_begin), md_theme.syntax.for_kind(span.kind));
                }
                cursor = std::max(cursor, local_end);
                if (span.end <= line_end) {
                    ++index;
                } else {
                    break;
                }
            }
            if (cursor < raw.size()) {
                line.append(raw.substr(cursor), md_theme.code_block);
            }
            span_index = index;
            return line;
        }

        void push_code_block(
          std::vector<styled_line>& out,
          std::string_view          body,
          std::string_view          info,
          int                       width,
          markdown_theme const&     md_theme) {
            auto language = syntax::language_for_fence(info);
            if (language.empty()) {
                language = std::string(syntax::language_for_content(body));
            }
            auto const  spans      = syntax::highlight(language, body);
            std::size_t span_index = 0;
            std::size_t start      = 0;
            while (start <= body.size()) {
                auto const end  = body.find('\n', start);
                auto const raw  = end == std::string_view::npos ? body.substr(start) : body.substr(start, end - start);
                auto const line = styled_code_line(raw, start, spans, span_index, md_theme);
                push_styled_code_line(out, line, width, md_theme.code_block, /*pad_left=*/true);
                if (end == std::string_view::npos) {
                    break;
                }
                start = end + 1;
            }
        }

        void push_table(std::vector<styled_line>&                    out,
                        std::vector<std::vector<std::string>> const& rows,
                        std::vector<align> const&                    aligns,
                        int                                          width,
                        markdown_theme const&                        md) {
            std::size_t columns = 0;
            for (auto const& row : rows) {
                columns = std::max(columns, row.size());
            }
            if (columns == 0) {
                return;
            }

            // Render every cell's inline Markdown first, so column widths are
            // measured from the visible text (markers and badges consumed).
            std::vector<std::vector<styled_line>> rendered(rows.size());
            std::vector<int>                      widths(columns, 1);
            for (std::size_t row_index = 0; row_index < rows.size(); ++row_index) {
                rendered[row_index].resize(columns);
                style const base = row_index == 0 ? md.table_header : md.base;
                for (std::size_t column = 0; column < columns; ++column) {
                    styled_line content;
                    if (column < rows[row_index].size()) {
                        append_inline(rows[row_index][column], md, base, content);
                    }
                    widths[column]              = std::max({widths[column], 1, content.width()});
                    rendered[row_index][column] = std::move(content);
                }
            }

            auto const total_width = [&] {
                int total = 1;
                for (int const value : widths) {
                    total += value + 3;
                }
                return total;
            };
            while (total_width() > width) {
                std::size_t widest = 0;
                for (std::size_t column = 1; column < columns; ++column) {
                    if (widths[column] > widths[widest]) {
                        widest = column;
                    }
                }
                if (widths[widest] <= 1) {
                    break;
                }
                --widths[widest];
            }

            auto const border = [&](char32_t left, char32_t middle, char32_t right) {
                styled_line row;
                row.append(encode_utf8(left), md.table_border);
                for (std::size_t column = 0; column < columns; ++column) {
                    row.append(repeat(U'─', widths[column] + 2), md.table_border);
                    row.append(encode_utf8(column + 1 == columns ? right : middle), md.table_border);
                }
                out.push_back(std::move(row));
            };

            auto const render_row = [&](std::size_t row_index, bool header) {
                std::vector<std::vector<styled_line>> wrapped(columns);
                std::size_t                           height = 1;
                for (std::size_t column = 0; column < columns; ++column) {
                    auto lines = wrap_lines({rendered[row_index][column]}, widths[column]);
                    if (lines.empty()) {
                        lines.emplace_back();
                    }
                    height          = std::max(height, lines.size());
                    wrapped[column] = std::move(lines);
                }

                style const row_style = header ? md.table_header : md.base;
                for (std::size_t line_index = 0; line_index < height; ++line_index) {
                    styled_line line;
                    line.append("│", md.table_border);
                    for (std::size_t column = 0; column < columns; ++column) {
                        styled_line const empty;
                        auto const&       cell_line =
                          line_index < wrapped[column].size() ? wrapped[column][line_index] : empty;
                        int const   used  = cell_line.width();
                        int const   slack = std::max(0, widths[column] - used);
                        align const mode  = column < aligns.size() ? aligns[column] : align::left;
                        int         left  = 0;
                        int         right = 0;
                        if (mode == align::right) {
                            left = slack;
                        } else if (mode == align::center) {
                            left  = slack / 2;
                            right = slack - left;
                        } else {
                            right = slack;
                        }
                        line.append(" ", md.table_border);
                        line.append(spaces(left), row_style);
                        for (auto const& span : cell_line.spans) {
                            line.append(span.text, span.st);
                        }
                        line.append(spaces(right), row_style);
                        line.append(" ", md.table_border);
                        line.append("│", md.table_border);
                    }
                    out.push_back(std::move(line));
                }
            };

            border(U'┌', U'┬', U'┐');
            render_row(0, true);
            border(U'├', U'┼', U'┤');
            for (std::size_t index = 1; index < rows.size(); ++index) {
                render_row(index, false);
            }
            border(U'└', U'┴', U'┘');
        }

    } // namespace

    markdown_theme make_markdown_theme(theme const& t, style const& base) {
        markdown_theme md;
        md.base = base;
        for (auto& heading : md.heading) {
            heading = base.with_fg(t.accent).with_attrs(attr_bold);
        }
        // Deeper headings are less shouty: bold in the normal foreground.
        for (std::size_t level = 2; level < 6; ++level) {
            md.heading[level] = base.with_attrs(attr_bold);
        }
        md.code          = t.code_style();
        md.code_block    = t.code_style();
        md.code_fence    = base.with_fg(t.muted).with_attrs(attr_dim);
        md.link          = base.with_fg(t.link).with_attrs(attr_underline);
        md.link_url      = base.with_fg(t.muted).with_attrs(attr_underline);
        md.quote         = base.with_fg(t.quote).with_attrs(attr_italic);
        md.quote_bar     = base.with_fg(t.accent);
        md.bullet        = base.with_fg(t.accent).with_attrs(attr_bold);
        md.rule          = base.with_fg(t.border);
        md.table_border  = base.with_fg(t.border);
        md.table_header  = base.with_fg(t.accent).with_attrs(attr_bold);
        auto const badge = [&](color const& fill) {
            return base.with_fg(t.bg).with_bg(fill).with_attrs(attr_bold);
        };
        md.badge_success = badge(t.success);
        md.badge_error   = badge(t.error);
        md.badge_warning = badge(t.warning);
        md.badge_info    = badge(t.accent);
        md.badge_neutral = badge(t.muted);
        md.badge_tool    = badge(t.tool);
        md.syntax        = make_syntax_theme(t, md.code_block);
        return md;
    }

    std::vector<styled_line> render_markdown(std::string_view text, int width, markdown_theme const& md) {
        std::vector<styled_line> out;
        auto const               lines = split_newlines(text);
        int const                w     = std::max(1, width);

        bool        in_file_block = false;
        std::size_t index         = 0;
        while (index < lines.size()) {
            auto const line = std::string_view(lines[index]);

            if (is_blank(line)) {
                if (!out.empty() && !out.back().spans.empty()) {
                    out.emplace_back();
                }
                ++index;
                continue;
            }

            if (is_file_close_line(line)) {
                in_file_block = false;
                ++index;
                continue;
            }

            file_tag_info tag;
            if (parse_file_tag_line(line, tag)) {
                in_file_block = true;
                push_file_header(out, tag, w, md);
                ++index;
                continue;
            }

            if (in_file_block && is_file_metadata_line(line)) {
                ++index;
                continue;
            }

            std::string_view fence_info;
            if (parse_fence(line, fence_info)) {
                push_fence(out, fence_info, w, md);
                ++index;
                std::string body;
                bool        first    = true;
                bool        has_body = false;
                bool        closed   = false;
                while (index < lines.size()) {
                    auto const       code_line = std::string_view(lines[index]);
                    std::string_view ignored;
                    if (parse_fence(code_line, ignored)) {
                        closed = true;
                        ++index;
                        break;
                    }
                    if (!first) {
                        body += '\n';
                    }
                    body     += code_line;
                    first     = false;
                    has_body  = true;
                    ++index;
                }
                if (has_body) {
                    push_code_block(out, body, fence_info, w, md);
                }
                if (closed) {
                    push_fence(out, {}, w, md);
                }
                continue;
            }

            // Setext heading: a text line followed by `===` or `---`.
            if (index + 1 < lines.size() && setext_level(lines[index + 1]) > 0 && heading_level(line) == 0 &&
                !is_block_start(lines, index))
            {
                int const   level = setext_level(lines[index + 1]);
                styled_line content;
                append_inline(trim_view(line), md, md.heading[level - 1], content);
                auto wrapped = wrap_lines({content}, w);
                for (auto& wrapped_line : wrapped) {
                    out.push_back(std::move(wrapped_line));
                }
                index += 2;
                continue;
            }

            if (is_rule(line)) {
                push_rule(out, w, md);
                ++index;
                continue;
            }

            if (int const level = heading_level(line); level > 0) {
                auto const  trimmed = lstrip_view(line);
                styled_line content;
                append_inline(lstrip_view(trimmed.substr(static_cast<std::size_t>(level))),
                              md,
                              md.heading[level - 1],
                              content);
                auto wrapped = wrap_lines({content}, w);
                for (auto& wrapped_line : wrapped) {
                    out.push_back(std::move(wrapped_line));
                }
                ++index;
                continue;
            }

            if (is_quote_line(line)) {
                int         depth        = 0;
                auto const  content_text = strip_quote(line, depth);
                styled_line prefix;
                for (int level = 0; level < depth; ++level) {
                    prefix.append("│ ", md.quote_bar);
                }
                styled_line content;
                append_inline(content_text, md, md.quote, content);
                push_wrapped(out, content, w, prefix, prefix);
                ++index;
                continue;
            }

            if (auto const item = parse_list(line); item.has_value()) {
                int const   level = std::max(0, item->indent / 2);
                std::string marker;
                if (item->task) {
                    marker = item->checked ? "☑ " : "☐ ";
                } else if (item->ordered) {
                    marker = std::to_string(item->number) + ". ";
                } else {
                    marker = "• ";
                }
                styled_line first;
                first.append(spaces(level * 2), md.base);
                first.append(marker, md.bullet);
                styled_line continuation;
                continuation.append(spaces(level * 2 + visible_width(marker)), md.base);

                styled_line content;
                append_inline(item->content, md, md.base, content);
                push_wrapped(out, content, w, first, continuation);
                ++index;
                continue;
            }

            if (has_pipe(line) && index + 1 < lines.size() && is_table_separator(lines[index + 1])) {
                std::vector<std::vector<std::string>> rows;
                rows.push_back(split_row(line));
                std::vector<align> aligns;
                for (auto const& cell : split_row(lines[index + 1])) {
                    aligns.push_back(cell_align(cell));
                }
                index += 2;
                while (index < lines.size() && !is_blank(lines[index]) && has_pipe(lines[index])) {
                    rows.push_back(split_row(lines[index]));
                    ++index;
                }
                push_table(out, rows, aligns, w, md);
                continue;
            }

            // Paragraph: join consecutive plain lines, then wrap.
            std::string paragraph;
            while (index < lines.size() && !is_blank(lines[index]) && !is_block_start(lines, index) &&
                   !(in_file_block && is_file_metadata_line(lines[index])))
            {
                if (!paragraph.empty()) {
                    paragraph += ' ';
                }
                paragraph += std::string(trim_view(lines[index]));
                ++index;
            }
            if (paragraph.empty()) {
                ++index;
                continue;
            }
            styled_line content;
            append_inline(paragraph, md, md.base, content);
            auto wrapped = wrap_lines({content}, w);
            for (auto& wrapped_line : wrapped) {
                out.push_back(std::move(wrapped_line));
            }
        }
        return out;
    }

    std::vector<styled_line>
    render_preformatted(std::string_view text, int width, markdown_theme const& md_theme, std::string_view language) {
        std::vector<styled_line> out;
        int const                inner_width = std::max(1, width);
        auto                     lang        = syntax::canonical_language(language);
        if (lang.empty()) {
            lang = std::string(syntax::language_for_content(text));
        }
        auto const  spans      = syntax::highlight(lang, text);
        std::size_t span_index = 0;
        std::size_t start      = 0;
        while (start <= text.size()) {
            auto const end  = text.find('\n', start);
            auto const raw  = end == std::string_view::npos ? text.substr(start) : text.substr(start, end - start);
            auto const line = styled_code_line(raw, start, spans, span_index, md_theme);
            // Output already sits inside a padded panel, so don't add a second
            // leading space here; the block inset supplies the padding.
            push_styled_code_line(out, line, inner_width, md_theme.code_block, /*pad_left=*/false);
            if (end == std::string_view::npos) {
                break;
            }
            start = end + 1;
        }
        return out;
    }

    std::vector<styled_line>
    render_inline(std::string_view text, int width, markdown_theme const& md, style const& base) {
        std::vector<styled_line> out;
        int const                w = std::max(1, width);
        for (auto const& raw : split_newlines(text)) {
            styled_line content;
            append_inline(raw, md, base, content);
            auto wrapped = wrap_lines({content}, w);
            for (auto& line : wrapped) {
                out.push_back(std::move(line));
            }
        }
        return out;
    }

} // namespace dana::tui
