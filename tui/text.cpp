#include "text.hpp"

#include <algorithm>
#include <cctype>
#include <cwchar>
#include <string>
#include <vector>

namespace dana::tui {

    namespace {

        // Append a codepoint to a styled line, merging with the previous span when
        // the style is unchanged.
        void append_cp(styled_line& line, char32_t cp, style const& st) {
            std::string const bytes = encode_utf8(cp);
            if (!line.spans.empty() && line.spans.back().st == st) {
                line.spans.back().text += bytes;
            } else {
                line.spans.push_back(styled_span{bytes, st});
            }
        }

        struct flat_cell {
            char32_t cp = U' ';
            style    st{};
            int      w = 1;
        };

        styled_line from_cells(std::vector<flat_cell> const& cells) {
            styled_line out;
            for (auto const& cell : cells) {
                append_cp(out, cell.cp, cell.st);
            }
            return out;
        }

        // A tiny inline Markdown scanner: `code`, **bold**, *italic*, ~~strike~~.
        void parse_inline(std::string_view text, style const& base, style const& code, styled_line& out) {
            std::string buffer;
            auto        flush = [&] {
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
                        out.append(text.substr(index + 1, close - index - 1), code);
                        index = close + 1;
                        continue;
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
                    if (close != std::string_view::npos && close > index + 1) {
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

    } // namespace

    int styled_line::width() const {
        int total = 0;
        for (auto const& span : spans) {
            total += visible_width(span.text);
        }
        return total;
    }

    void styled_line::append(std::string_view text, style const& st) {
        if (text.empty()) {
            return;
        }
        if (!spans.empty() && spans.back().st == st) {
            spans.back().text.append(text);
        } else {
            spans.push_back(styled_span{std::string(text), st});
        }
    }

    styled_line line_of(std::string_view text, style const& st) {
        styled_line out;
        out.append(text, st);
        return out;
    }

    std::vector<styled_line> wrap_lines(std::vector<styled_line> const& lines, int width) {
        if (width <= 0) {
            return lines;
        }

        std::vector<styled_line> out;
        for (auto const& line : lines) {
            std::vector<flat_cell> cells;
            for (auto const& span : line.spans) {
                for (char32_t const cp : decode_utf8(span.text)) {
                    cells.push_back(flat_cell{cp, span.st, codepoint_width(cp)});
                }
            }

            std::vector<flat_cell> current;
            int                    column     = 0;
            std::size_t            last_space = std::string::npos;

            for (auto const& cell : cells) {
                if (column + cell.w > width && !current.empty()) {
                    if (last_space != std::string::npos) {
                        std::vector<flat_cell> head(current.begin(),
                                                    current.begin() + static_cast<std::ptrdiff_t>(last_space));
                        std::vector<flat_cell> tail(current.begin() + static_cast<std::ptrdiff_t>(last_space) + 1,
                                                    current.end());
                        out.push_back(from_cells(head));
                        current = std::move(tail);
                    } else {
                        out.push_back(from_cells(current));
                        current.clear();
                    }
                    column     = 0;
                    last_space = std::string::npos;
                    for (std::size_t index = 0; index < current.size(); ++index) {
                        column += current[index].w;
                        if (current[index].cp == U' ' && index > 0) {
                            last_space = index;
                        }
                    }
                }
                // A space that starts a fresh line is dropped by the break.
                if (cell.cp == U' ' && current.empty()) {
                    continue;
                }
                current.push_back(cell);
                column += cell.w;
                if (cell.cp == U' ' && current.size() > 1) {
                    last_space = current.size() - 1;
                }
            }
            out.push_back(from_cells(current));
        }
        return out;
    }

    std::vector<styled_line>
    markdown_lines(std::string_view text, int width, style const& base, style const& code, color const& accent) {
        std::vector<styled_line> lines;
        bool                     in_code = false;

        for (auto const& raw : split_newlines(text)) {
            std::string_view line = raw;
            if (line.starts_with("```") || line.starts_with("~~~")) {
                in_code = !in_code;
                styled_line fence;
                fence.append(raw, base.with_attrs(attr_dim));
                lines.push_back(std::move(fence));
                continue;
            }
            if (in_code) {
                styled_line out;
                out.append(raw.empty() ? std::string_view{" "} : line, code);
                lines.push_back(std::move(out));
                continue;
            }
            if (!line.empty() && line.front() == '#') {
                std::size_t level = 0;
                while (level < line.size() && line[level] == '#') {
                    ++level;
                }
                if (level < line.size() && line[level] == ' ') {
                    line.remove_prefix(level + 1);
                }
                styled_line out;
                out.append(line, base.with_attrs(attr_bold).with_fg(accent));
                lines.push_back(std::move(out));
                continue;
            }
            styled_line out;
            parse_inline(line, base, code, out);
            if (out.spans.empty()) {
                out.append("", base);
            }
            lines.push_back(std::move(out));
        }
        return wrap_lines(lines, width);
    }

    std::vector<std::string> split_newlines(std::string_view text) {
        std::vector<std::string> out;
        std::size_t              start = 0;
        while (start <= text.size()) {
            auto const end = text.find('\n', start);
            if (end == std::string_view::npos) {
                out.emplace_back(text.substr(start));
                break;
            }
            out.emplace_back(text.substr(start, end - start));
            start = end + 1;
        }
        return out;
    }

} // namespace dana::tui
