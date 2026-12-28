

#include "agent.hpp"

#include "../../text.hpp"
#include "../../types.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace dana::tui::detail {

    std::vector<std::string> agent_argv(
      std::string const&              prompt_binary,
      std::string const&              provider,
      std::string const&              model,
      std::vector<std::string> const& extra,
      bool                            yes) {
        std::vector<std::string> argv{prompt_binary, "--acp-agent"};
        if (provider.empty()) {
            // No provider: the agent builds a prompt chain and only runs
            // `.ai.*`/`.chat.*` when the input names one.
            argv.emplace_back("--chain");
        } else {
            argv.emplace_back("--provider");
            argv.push_back(provider);
        }
        if (yes) {
            argv.emplace_back("--yes");
        }
        if (!model.empty()) {
            argv.emplace_back("-m");
            argv.push_back(model);
        }
        for (auto const& argument : extra) {
            argv.push_back(argument);
        }
        return argv;
    }

    struct agent_palette_entry {
        std::string_view name;
        std::uint8_t     red;
        std::uint8_t     green;
        std::uint8_t     blue;
    };

    constexpr std::array<agent_palette_entry, 3> kAgentPalette{
      {
       {.name = "plain", .red = 0xa9, .green = 0xb1, .blue = 0xd6},
       {.name = "plan", .red = 0xe0, .green = 0xaf, .blue = 0x68},
       {.name = "build", .red = 0x7a, .green = 0xa2, .blue = 0xf7},
       },
    };

    // A stable mid-tone derived from the agent name. `salt` lets the caller

    [[nodiscard]] color hashed_agent_color(std::string_view const name, std::uint32_t const salt) noexcept {
        // FNV-1a, fixed here rather than `std::hash` so a name maps to the
        // same color across builds and standard libraries.
        constexpr std::uint32_t kFnvOffsetBasis = 2'166'136'261U;
        constexpr std::uint32_t kFnvPrime       = 16'777'619U;
        constexpr std::uint8_t  kChannelFloor   = 96U;
        constexpr std::uint8_t  kChannelSpan    = 0x7FU;
        constexpr unsigned      kChannelShift   = 8U;

        std::uint32_t hash = kFnvOffsetBasis;
        for (char const value : name) {
            hash ^= static_cast<std::uint8_t>(value);
            hash *= kFnvPrime;
        }
        hash               += salt * 2'654'435'761U;
        // Keep every channel in a readable mid-tone range.
        auto const channel  = [&hash](unsigned shift) {
            return static_cast<std::uint8_t>(kChannelFloor + ((hash >> shift) & kChannelSpan));
        };
        return color::rgb(channel(0U), channel(kChannelShift), channel(2U * kChannelShift));
    }

    [[nodiscard]] color tool_color_for(std::string_view name) {
        return hashed_agent_color(name, 1U);
    }

    [[nodiscard]] styled_line style_script_line(std::string_view text, style const& base) {
        styled_line out;
        std::size_t plain_start = 0;
        std::size_t index       = 0;
        bool        token_start = true;
        bool        in_single   = false;
        bool        in_double   = false;
        bool        escaped     = false;
        while (index < text.size()) {
            char const character = text.at(index);
            if (escaped) {
                escaped     = false;
                token_start = false;
                ++index;
                continue;
            }
            if (in_double && character == '\\') {
                escaped     = true;
                token_start = false;
                ++index;
                continue;
            }
            if (!in_double && character == '\'') {
                in_single   = !in_single;
                token_start = false;
                ++index;
                continue;
            }
            if (!in_single && character == '"') {
                in_double   = !in_double;
                token_start = false;
                ++index;
                continue;
            }
            if (!in_single && !in_double && std::isspace(static_cast<std::uint8_t>(character)) != 0) {
                token_start = true;
                ++index;
                continue;
            }
            if (!in_single && !in_double && token_start && character == '.' && index + 1 < text.size()) {
                std::size_t end = index + 1;
                while (end < text.size()) {
                    char const next = text.at(end);
                    if (std::isspace(static_cast<std::uint8_t>(next)) != 0 || next == '\'' || next == '"') {
                        break;
                    }
                    ++end;
                }
                if (end > index + 1) {
                    out.append(text.substr(plain_start, index - plain_start), base);
                    std::string_view const token = text.substr(index, end - index);
                    out.append(token, base.with_fg(tool_color_for(token)).with_attrs(attr_bold));
                    index       = end;
                    plain_start = index;
                    token_start = false;
                    continue;
                }
            }
            token_start = false;
            ++index;
        }
        out.append(text.substr(plain_start), base);
        return out;
    }

    std::vector<color> builtin_agent_colors() {
        std::vector<color> colors;
        colors.reserve(kAgentPalette.size());
        for (auto const& item : kAgentPalette) {
            colors.push_back(color::rgb(item.red, item.green, item.blue));
        }
        return colors;
    }

    std::optional<color> builtin_agent_color(std::string_view name) noexcept {
        for (auto const& item : kAgentPalette) {
            if (item.name == name) {
                return color::rgb(item.red, item.green, item.blue);
            }
        }
        return std::nullopt;
    }

    [[nodiscard]] color agent_color_for(std::string_view const name) noexcept {
        for (auto const& item : kAgentPalette) {
            if (item.name == name) {
                return color::rgb(item.red, item.green, item.blue);
            }
        }
        return hashed_agent_color(name, 0U);
    }

    [[nodiscard]] color unique_agent_color(std::string_view name, std::vector<color> const& used) {
        for (std::uint32_t salt = 0; salt < 1024U; ++salt) {
            color const candidate = hashed_agent_color(name, salt);
            if (std::ranges::find(used, candidate) == used.end()) {
                return candidate;
            }
        }
        return hashed_agent_color(name, static_cast<std::uint32_t>(used.size()));
    }

} // namespace dana::tui::detail
