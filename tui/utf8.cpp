#include "types.hpp"

#include <cwchar>
#include <string>
#include <string_view>
#include <vector>
#include <cstdint>

namespace dana::tui {

    namespace {

        constexpr char32_t kReplacement = U'\uFFFD';

        bool is_continuation(std::uint8_t byte) {
            return (byte & 0xC0U) == 0x80U;
        }

    } // namespace

    std::string encode_utf8(char32_t codepoint) {
        std::string out;
        if (codepoint <= 0x7FU) {
            out.push_back(static_cast<char>(codepoint));
            return out;
        }
        if (codepoint <= 0x7FFU) {
            out.push_back(static_cast<char>(0xC0U | (codepoint >> 6U)));
            out.push_back(static_cast<char>(0x80U | (codepoint & 0x3FU)));
            return out;
        }
        if (codepoint <= 0xFFFFU) {
            out.push_back(static_cast<char>(0xE0U | (codepoint >> 12U)));
            out.push_back(static_cast<char>(0x80U | ((codepoint >> 6U) & 0x3FU)));
            out.push_back(static_cast<char>(0x80U | (codepoint & 0x3FU)));
            return out;
        }
        out.push_back(static_cast<char>(0xF0U | (codepoint >> 18U)));
        out.push_back(static_cast<char>(0x80U | ((codepoint >> 12U) & 0x3FU)));
        out.push_back(static_cast<char>(0x80U | ((codepoint >> 6U) & 0x3FU)));
        out.push_back(static_cast<char>(0x80U | (codepoint & 0x3FU)));
        return out;
    }

    std::vector<char32_t> decode_utf8(std::string_view text) {
        std::vector<char32_t> out;
        out.reserve(text.size());
        std::size_t index = 0;
        while (index < text.size()) {
            std::uint8_t const lead   = static_cast<std::uint8_t>(text[index]);
            std::size_t         length = 0;
            char32_t            cp     = kReplacement;
            if (lead < 0x80U) {
                length = 1;
                cp     = lead;
            } else if ((lead & 0xE0U) == 0xC0U) {
                length = 2;
                cp     = lead & 0x1FU;
            } else if ((lead & 0xF0U) == 0xE0U) {
                length = 3;
                cp     = lead & 0x0FU;
            } else if ((lead & 0xF8U) == 0xF0U) {
                length = 4;
                cp     = lead & 0x07U;
            } else {
                out.push_back(kReplacement);
                ++index;
                continue;
            }

            if (index + length > text.size()) {
                out.push_back(kReplacement);
                break;
            }
            bool valid = true;
            for (std::size_t offset = 1; offset < length; ++offset) {
                std::uint8_t const next = static_cast<std::uint8_t>(text[index + offset]);
                if (!is_continuation(next)) {
                    valid = false;
                    break;
                }
                cp = (cp << 6U) | (next & 0x3FU);
            }
            if (!valid) {
                out.push_back(kReplacement);
                ++index;
                continue;
            }
            out.push_back(cp);
            index += length;
        }
        return out;
    }

    int codepoint_width(char32_t codepoint) {
        if (codepoint == 0) {
            return 0;
        }
        if (codepoint < 32 || (codepoint >= 0x7F && codepoint < 0xA0)) {
            return 0;
        }
        int const width = ::wcwidth(static_cast<wchar_t>(codepoint));
        return width < 0 ? 1 : width;
    }

    int visible_width(std::string_view text) {
        int total = 0;
        for (char32_t const cp : decode_utf8(text)) {
            total += codepoint_width(cp);
        }
        return total;
    }

    std::size_t prev_codepoint(std::string_view text, std::size_t offset) {
        if (offset == 0) {
            return 0;
        }
        std::size_t index = offset - 1;
        while (index > 0 && is_continuation(static_cast<std::uint8_t>(text[index]))) {
            --index;
        }
        return index;
    }

    std::size_t next_codepoint(std::string_view text, std::size_t offset) {
        if (offset >= text.size()) {
            return text.size();
        }
        std::size_t index = offset + 1;
        while (index < text.size() && is_continuation(static_cast<std::uint8_t>(text[index]))) {
            ++index;
        }
        return index;
    }

} // namespace dana::tui
