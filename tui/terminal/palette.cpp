#include "palette.hpp"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <string>

namespace dana::tui {

    namespace {

        int hex_value(char const c) {
            if (c >= '0' && c <= '9') {
                return c - '0';
            }
            if (c >= 'a' && c <= 'f') {
                return 10 + (c - 'a');
            }
            if (c >= 'A' && c <= 'F') {
                return 10 + (c - 'A');
            }
            return -1;
        }

        std::optional<std::uint8_t> parse_channel(std::string_view text) {
            if (text.empty() || text.size() > 4) {
                return std::nullopt;
            }
            unsigned value = 0;
            for (char const c : text) {
                int const digit = hex_value(c);
                if (digit < 0) {
                    return std::nullopt;
                }
                value = (value << 4U) | static_cast<unsigned>(digit);
            }
            switch (text.size()) {
                case 1: return static_cast<std::uint8_t>(value * 17U);
                case 2: return static_cast<std::uint8_t>(value);
                case 3: return static_cast<std::uint8_t>((value * 255U + 2047U) / 4095U);
                default: return static_cast<std::uint8_t>(value >> 8U);
            }
        }

    } // namespace

    bool empty(terminal_palette const& palette) noexcept {
        if (palette.fg || palette.bg) {
            return false;
        }
        return std::ranges::all_of(palette.ansi, [&](auto const& entry) noexcept {
            return !entry;
        });
    }

    bool complete(terminal_palette const& palette) noexcept {
        if (!palette.fg || !palette.bg) {
            return false;
        }
        return std::ranges::all_of(palette.ansi, [&](auto const& entry) noexcept {
            return static_cast<bool>(entry);
        });
    }

    std::string terminal_color_query() {
        std::string query = "\x1b]10;?\x07\x1b]11;?\x07";
        for (int index = 0; index < 16; ++index) {
            query += "\x1b]4;";
            query += std::to_string(index);
            query += ";?\x07";
        }
        return query;
    }

    std::optional<color> parse_osc_color(std::string_view spec) {
        if (spec.starts_with("rgb:")) {
            spec.remove_prefix(4);
        } else if (spec.starts_with('#') && spec.size() == 7) {
            auto const r = parse_channel(spec.substr(1, 2));
            auto const g = parse_channel(spec.substr(3, 2));
            auto const b = parse_channel(spec.substr(5, 2));
            if (!r || !g || !b) {
                return std::nullopt;
            }
            return color::rgb(*r, *g, *b);
        } else {
            return std::nullopt;
        }

        auto const first  = spec.find('/');
        auto const second = first == std::string_view::npos ? first : spec.find('/', first + 1);
        if (first == std::string_view::npos || second == std::string_view::npos ||
            spec.find('/', second + 1) != std::string_view::npos)
        {
            return std::nullopt;
        }
        auto const r = parse_channel(spec.substr(0, first));
        auto const g = parse_channel(spec.substr(first + 1, second - first - 1));
        auto const b = parse_channel(spec.substr(second + 1));
        if (!r || !g || !b) {
            return std::nullopt;
        }
        return color::rgb(*r, *g, *b);
    }

    void parse_osc_palette_sequence(std::string_view body, terminal_palette& out) {
        std::array<std::string_view, 40> fields{};
        std::size_t                      count = 0;
        std::size_t                      start = 0;
        while (start <= body.size() && count < fields.size()) {
            auto const end = body.find(';', start);
            if (end == std::string_view::npos) {
                fields[count++] = body.substr(start);
                break;
            }
            fields[count++] = body.substr(start, end - start);
            start           = end + 1;
        }
        if (count == 0) {
            return;
        }

        if (fields[0] == "10" && count >= 2) {
            if (auto parsed = parse_osc_color(fields[1])) {
                out.fg = parsed;
            }
            return;
        }
        if (fields[0] == "11" && count >= 2) {
            if (auto parsed = parse_osc_color(fields[1])) {
                out.bg = parsed;
            }
            return;
        }
        if (fields[0] != "4") {
            return;
        }
        for (std::size_t index = 1; index + 1 < count; index += 2) {
            auto const& index_text = fields[index];
            if (index_text.empty() || index_text.size() > 2) {
                continue;
            }
            int  value = 0;
            bool valid = true;
            for (char const c : index_text) {
                if (c < '0' || c > '9') {
                    valid = false;
                    break;
                }
                value = value * 10 + (c - '0');
            }
            if (!valid || value < 0 || value >= 16) {
                continue;
            }
            if (auto parsed = parse_osc_color(fields[index + 1])) {
                out.ansi[static_cast<std::size_t>(value)] = parsed;
            }
        }
    }

    void consume_palette_responses(std::string& pending, terminal_palette& out) {
        std::size_t offset = 0;
        while (offset < pending.size()) {
            auto const start = pending.find("\x1b]", offset);
            if (start == std::string::npos) {
                if (!pending.empty() && pending.back() == '\x1b') {
                    pending = "\x1b";
                } else {
                    pending.clear();
                }
                return;
            }

            std::size_t end      = std::string::npos;
            std::size_t term_len = 0;
            for (std::size_t index = start + 2; index < pending.size(); ++index) {
                if (pending[index] == '\x07') {
                    end      = index;
                    term_len = 1;
                    break;
                }
                if (pending[index] == '\x1b' && index + 1 < pending.size() && pending[index + 1] == '\\') {
                    end      = index;
                    term_len = 2;
                    break;
                }
            }
            if (end == std::string::npos) {
                pending.erase(0, start);
                return;
            }

            std::string_view const body(pending.data() + start + 2, end - (start + 2));
            parse_osc_palette_sequence(body, out);
            offset = end + term_len;
        }
        pending.clear();
    }

} // namespace dana::tui
