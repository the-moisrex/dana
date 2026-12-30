

#include "formatting.hpp"

#include "../../core/sanitize.hpp"
#include "../../text.hpp"
#include "../../types.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <ctime>
#include <string>
#include <string_view>

namespace dana::tui::detail {

    constexpr double      kSecondsPerMinute = 60.0;
    constexpr double      kSecondsPerHour   = 3600.0;
    constexpr double      kSecondsPerDay    = 86'400.0;
    constexpr double      kDaysPerWeek      = 7.0;
    constexpr std::size_t kTimeBufferSize   = 32;

    constexpr std::uint32_t kBase64ShiftHigh = 18U;
    constexpr std::uint32_t kBase64ShiftMid  = 12U;
    constexpr std::uint32_t kBase64ShiftLow  = 6U;
    constexpr std::uint32_t kBase64IndexMask = 63U;

    std::string command_slug(std::string_view label) {
        auto const  end = label.find_first_of(" \t");
        std::string out(label.substr(0, end));
        for (char& character : out) {
            character = static_cast<char>(std::tolower(static_cast<std::uint8_t>(character)));
        }
        return out;
    }

    std::string capitalize_first(std::string_view text) {
        std::string out(text);
        if (!out.empty()) {
            out.front() = static_cast<char>(std::toupper(static_cast<std::uint8_t>(out.front())));
        }
        return out;
    }

    acp::token_usage usage_from_json(nlohmann::json const& data) {
        acp::token_usage usage;
        if (!data.is_object()) {
            return usage;
        }
        auto const number = [&data](char const* key) -> std::int64_t {
            auto const entry = data.find(key);
            if (entry == data.end() || !entry->is_number()) {
                return 0;
            }
            return entry->get<std::int64_t>();
        };
        usage.prompt_tokens = number("promptTokens");
        if (usage.prompt_tokens == 0) {
            usage.prompt_tokens = number("prompt_tokens");
        }
        if (usage.prompt_tokens == 0) {
            usage.prompt_tokens = number("inputTokens");
        }
        usage.completion_tokens = number("completionTokens");
        if (usage.completion_tokens == 0) {
            usage.completion_tokens = number("completion_tokens");
        }
        if (usage.completion_tokens == 0) {
            usage.completion_tokens = number("outputTokens");
        }
        usage.total_tokens = number("totalTokens");
        if (usage.total_tokens == 0) {
            usage.total_tokens = number("total_tokens");
        }
        if (usage.total_tokens == 0) {
            usage.total_tokens = usage.prompt_tokens + usage.completion_tokens;
        }
        return usage;
    }

    std::string format_usage(acp::token_usage const& usage) {
        auto const total = usage.total_tokens != 0 ? usage.total_tokens : usage.prompt_tokens + usage.completion_tokens;
        if (total <= 0 && usage.prompt_tokens <= 0 && usage.completion_tokens <= 0) {
            return {};
        }
        std::string out = format_tokens(total) + " tok";
        if (usage.prompt_tokens > 0 || usage.completion_tokens > 0) {
            out +=
              " (" + format_tokens(usage.prompt_tokens) + " in · " + format_tokens(usage.completion_tokens) + " out)";
        }
        return out;
    }

    std::string response_footer(
      std::string_view        agent,
      std::string_view        model,
      std::int64_t            duration_ms,
      acp::token_usage const& usage,
      int                     exit_code) {
        std::vector<std::string> parts;
        if (!agent.empty()) {
            parts.emplace_back(capitalize_first(agent));
        }
        if (!model.empty()) {
            parts.emplace_back(model);
        }
        if (duration_ms >= 0) {
            auto const text = format_duration(duration_ms);
            if (!text.empty()) {
                parts.push_back(text);
            }
        }
        if (auto const text = format_usage(usage); !text.empty()) {
            parts.push_back(text);
        }
        if (exit_code >= 0) {
            parts.push_back("exit " + std::to_string(exit_code));
        }
        std::string out;
        for (std::size_t index = 0; index < parts.size(); ++index) {
            if (index != 0) {
                out += " · ";
            }
            out += parts.at(index);
        }
        return out;
    }

    styled_line styled_response_footer(
      std::string_view        agent,
      std::string_view        model,
      std::int64_t            duration_ms,
      acp::token_usage const& usage,
      int                     exit_code,
      style const&            agent_style,
      style const&            rest_style) {
        styled_line line;
        auto const  append = [&line, &rest_style](std::string_view text, style const& text_style) {
            if (!line.spans.empty()) {
                line.append(" · ", rest_style);
            }
            line.append(text, text_style);
        };
        if (!agent.empty()) {
            append(capitalize_first(agent), agent_style);
        }
        if (!model.empty()) {
            append(model, rest_style);
        }
        if (duration_ms >= 0) {
            auto const text = format_duration(duration_ms);
            if (!text.empty()) {
                append(text, rest_style);
            }
        }
        if (auto const text = format_usage(usage); !text.empty()) {
            append(text, rest_style);
        }
        if (exit_code >= 0) {
            append("exit " + std::to_string(exit_code), rest_style);
        }
        return line;
    }

    std::string relative_time(double epoch) {
        auto const now  = std::time(nullptr);
        auto const then = static_cast<std::time_t>(epoch);
        double     diff = std::difftime(now, then);
        diff            = std::max<double>(diff, 0);
        if (diff < kSecondsPerMinute) {
            return "just now";
        }
        if (diff < kSecondsPerHour) {
            return std::to_string(static_cast<int>(diff / kSecondsPerMinute)) + "m ago";
        }
        if (diff < kSecondsPerDay) {
            return std::to_string(static_cast<int>(diff / kSecondsPerHour)) + "h ago";
        }
        if (diff < kSecondsPerDay * kDaysPerWeek) {
            return std::to_string(static_cast<int>(diff / kSecondsPerDay)) + "d ago";
        }
        std::tm time_info{};
        localtime_r(&then, &time_info);
        std::array<char, kTimeBufferSize> buffer{};
        (void) std::strftime(buffer.data(), buffer.size(), "%Y-%m-%d", &time_info);
        return buffer.data();
    }

    std::string history_label(std::string const& text) {
        std::size_t const newline = text.find('\n');
        if (newline == std::string::npos) {
            return text;
        }
        return text.substr(0, newline) + " …";
    }

    std::string clip_to_width(std::string const& text, int columns) {
        if (columns <= 0) {
            return {};
        }
        if (visible_width(text) <= columns) {
            return text;
        }
        std::string out;
        int         used = 0;
        for (char32_t const codepoint : decode_utf8(text)) {
            int const width = codepoint_width(codepoint);
            if (used + width > columns - 1) {
                break;
            }
            out  += encode_utf8(codepoint);
            used += width;
        }
        out += "…";
        return out;
    }

    styled_line clip_styled_line(styled_line const& line, int columns) {
        styled_line out;
        if (columns <= 0) {
            return out;
        }
        int used = 0;
        for (auto const& span : line.spans) {
            if (used >= columns) {
                break;
            }
            int const span_width = visible_width(span.text);
            int const room       = columns - used;
            if (span_width <= room) {
                out.append(span.text, span.st);
                used += span_width;
                continue;
            }
            int const   budget = std::max(0, room - 1);
            std::string clipped;
            int         clipped_width = 0;
            for (char32_t const codepoint : decode_utf8(span.text)) {
                int const width = codepoint_width(codepoint);
                if (clipped_width + width > budget) {
                    break;
                }
                clipped       += encode_utf8(codepoint);
                clipped_width += width;
            }
            out.append(clipped, span.st);
            out.append("…", span.st);
            return out;
        }
        return out;
    }

    std::string shell_quote(std::string_view value) {
        std::string out = "'";
        for (char const character : value) {
            if (character == '\'') {
                out += "'\\''";
            } else {
                out += character;
            }
        }
        out += '\'';
        return out;
    }

    std::string_view strip_redaction_legend(std::string_view text) {
        if (!text.starts_with(sanitize::kRedactionLegend)) {
            return text;
        }
        text.remove_prefix(sanitize::kRedactionLegend.size());
        while (!text.empty() && (text.front() == '\n' || text.front() == '\r')) {
            text.remove_prefix(1);
        }
        return text;
    }

    styled_line make_line(std::string_view text, style const& text_style) {
        styled_line out;
        out.append(text, text_style);
        return out;
    }

    std::string repeat(char32_t codepoint, int count) {
        std::string const unit = encode_utf8(codepoint);
        std::string       out;
        for (int index = 0; index < count; ++index) {
            out += unit;
        }
        return out;
    }

    std::string base64_encode(std::string_view data) {
        static constexpr std::string_view alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        std::string                       out;
        out.reserve(((data.size() + 2) / 3) * 4);
        std::size_t index = 0;
        while (index + 3 <= data.size()) {
            std::uint32_t const value =
              (static_cast<std::uint32_t>(static_cast<std::uint8_t>(data.at(index))) << 16U) |
              (static_cast<std::uint32_t>(static_cast<std::uint8_t>(data.at(index + 1))) << 8U) |
              static_cast<std::uint32_t>(static_cast<std::uint8_t>(data.at(index + 2)));
            out   += alphabet.at((value >> kBase64ShiftHigh) & kBase64IndexMask);
            out   += alphabet.at((value >> kBase64ShiftMid) & kBase64IndexMask);
            out   += alphabet.at((value >> kBase64ShiftLow) & kBase64IndexMask);
            out   += alphabet.at(value & kBase64IndexMask);
            index += 3;
        }
        std::size_t const remaining = data.size() - index;
        if (remaining == 1) {
            std::uint32_t const value  = static_cast<std::uint32_t>(static_cast<std::uint8_t>(data.at(index))) << 16U;
            out                       += alphabet.at((value >> kBase64ShiftHigh) & kBase64IndexMask);
            out                       += alphabet.at((value >> kBase64ShiftMid) & kBase64IndexMask);
            out                       += "==";
        } else if (remaining == 2) {
            std::uint32_t const value =
              (static_cast<std::uint32_t>(static_cast<std::uint8_t>(data.at(index))) << 16U) |
              (static_cast<std::uint32_t>(static_cast<std::uint8_t>(data.at(index + 1))) << 8U);
            out += alphabet.at((value >> kBase64ShiftHigh) & kBase64IndexMask);
            out += alphabet.at((value >> kBase64ShiftMid) & kBase64IndexMask);
            out += alphabet.at((value >> kBase64ShiftLow) & kBase64IndexMask);
            out += '=';
        }
        return out;
    }

    std::string slice_columns(std::string_view const text, int const start_column, int const end_column) {
        std::string out;
        int         column = 0;
        for (char32_t const codepoint : decode_utf8(text)) {
            int const width = codepoint_width(codepoint);
            if (column + width > start_column && column < end_column) {
                out += encode_utf8(codepoint);
            }
            column += width;
            if (column >= end_column) {
                break;
            }
        }
        return out;
    }

    std::string pad_to_width(std::string const& text, int const columns) {
        int const width = visible_width(text);
        if (width >= columns) {
            return text;
        }
        return text + std::string(static_cast<std::size_t>(columns - width), ' ');
    }

    std::string component_text(std::string_view const kind, nlohmann::json const& data) {
        if (!data.is_object()) {
            return {};
        }
        if (kind == "notification") {
            auto       text = data.value("title", std::string{});
            auto const body = data.value("body", std::string{});
            if (!body.empty()) {
                if (!text.empty()) {
                    text += '\n';
                }
                text += body;
            }
            return text;
        }
        if (kind == "question") {
            std::string text;
            if (auto const items = data.find("items"); items != data.end() && items->is_array()) {
                for (auto const& item : *items) {
                    auto const header = item.value("header", std::string{});
                    if (!header.empty()) {
                        text += header;
                        text += '\n';
                    }
                    text += item.value("question", std::string{});
                    text += '\n';
                    if (auto const options = item.find("options"); options != item.end() && options->is_array()) {
                        for (auto const& option : *options) {
                            text                   += "  - ";
                            text                   += option.value("label", std::string{});
                            auto const description  = option.value("description", std::string{});
                            if (!description.empty()) {
                                text += ": ";
                                text += description;
                            }
                            text += '\n';
                        }
                    }
                }
            }
            return text;
        }
        return {};
    }

} // namespace dana::tui::detail
