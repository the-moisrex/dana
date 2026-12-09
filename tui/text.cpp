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
