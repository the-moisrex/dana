#include "text.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cwchar>
#include <format>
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
                line.spans.push_back(styled_span{.text = bytes, .st = st});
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
            spans.push_back(styled_span{.text = std::string(text), .st = st});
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
                    cells.push_back(flat_cell{.cp = cp, .st = span.st, .w = codepoint_width(cp)});
                }
            }

            std::vector<flat_cell> current;
            int                    column     = 0;
            std::size_t            last_space = std::string::npos;

            for (auto const& cell : cells) {
                if (column + cell.w > width && !current.empty()) {
                    if (last_space != std::string::npos) {
                        std::vector<flat_cell> const head(current.begin(),
                                                          current.begin() + static_cast<std::ptrdiff_t>(last_space));
                        std::vector<flat_cell>       tail(current.begin() + static_cast<std::ptrdiff_t>(last_space) + 1,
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

    std::string format_tokens(std::int64_t value) {
        constexpr std::int64_t kThousand = 1000;
        constexpr std::int64_t kMillion  = 1000 * kThousand;
        constexpr std::int64_t kBillion  = 1000 * kMillion;
        value                            = std::max<std::int64_t>(value, 0);
        if (value < kThousand) {
            return std::to_string(value);
        }
        if (value < kMillion) {
            return std::format("{:.1f}k", static_cast<double>(value) / static_cast<double>(kThousand));
        }
        if (value < kBillion) {
            return std::format("{:.1f}M", static_cast<double>(value) / static_cast<double>(kMillion));
        }
        return std::format("{:.1f}B", static_cast<double>(value) / static_cast<double>(kBillion));
    }

    std::string format_duration(std::int64_t milliseconds) {
        constexpr std::int64_t kMillisPerSecond  = 1000;
        constexpr std::int64_t kDecimalLimitMs   = 10 * kMillisPerSecond;
        constexpr std::int64_t kSecondsPerMinute = 60;
        constexpr std::int64_t kMinutesPerHour   = 60;
        if (milliseconds < 0) {
            return {};
        }
        if (milliseconds < kDecimalLimitMs) {
            return std::format("{:.1f}s", static_cast<double>(milliseconds) / static_cast<double>(kMillisPerSecond));
        }
        auto const total_seconds = std::max<std::int64_t>(
          1,
          std::llround(static_cast<double>(milliseconds) / static_cast<double>(kMillisPerSecond)));
        if (total_seconds < kSecondsPerMinute) {
            return std::format("{}s", total_seconds);
        }
        auto const minutes = total_seconds / kSecondsPerMinute;
        auto const seconds = total_seconds % kSecondsPerMinute;
        if (minutes < kMinutesPerHour) {
            if (seconds == 0) {
                return std::format("{}m", minutes);
            }
            return std::format("{}m {}s", minutes, seconds);
        }
        auto const hours       = minutes / kMinutesPerHour;
        auto const rem_minutes = minutes % kMinutesPerHour;
        if (rem_minutes == 0) {
            return std::format("{}h", hours);
        }
        return std::format("{}h {}m", hours, rem_minutes);
    }

} // namespace dana::tui
