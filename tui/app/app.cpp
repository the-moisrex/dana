#include "app.hpp"

#include "../../core/fs.hpp"
#include "../../core/git.hpp"
#include "../../core/sanitize.hpp"
#include "../../core/state.hpp"
#include "../../core/strings.hpp"
#include "../markdown/markdown.hpp"
#include "../text.hpp"
#include "../ui/fuzzy.hpp"
#include "../ui/history.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace dana::tui {

    namespace {

        using dana::text::trim_view;

        std::int64_t history_now_ms() {
            return std::chrono::duration_cast<std::chrono::milliseconds>(
                     std::chrono::system_clock::now().time_since_epoch())
              .count();
        }

        constexpr double      kSecondsPerMinute = 60.0;
        constexpr double      kSecondsPerHour   = 3600.0;
        constexpr double      kSecondsPerDay    = 86'400.0;
        constexpr double      kDaysPerWeek      = 7.0;
        constexpr std::size_t kTimeBufferSize   = 32;

        constexpr std::uint32_t kBase64ShiftHigh = 18U;
        constexpr std::uint32_t kBase64ShiftMid  = 12U;
        constexpr std::uint32_t kBase64ShiftLow  = 6U;
        constexpr std::uint32_t kBase64IndexMask = 63U;

        constexpr std::size_t      kCompletionBufferSize   = 4096;
        constexpr int              kCompletionDetailWidth  = 60;
        constexpr std::size_t      kMaxCompletions         = 8;
        constexpr int              kPageScrollRows         = 5;
        constexpr int              kHistoryLimit           = 500;
        constexpr int              kHistorySessionLimit    = 100;
        constexpr auto             kEscapeWindow           = std::chrono::milliseconds(500);
        constexpr std::size_t      kLogLimit               = 4000;
        constexpr std::size_t      kTabTitleMax            = 24;
        constexpr std::size_t      kShortIdLength          = 12;
        constexpr int              kStatusPathWidth        = 40;
        constexpr int              kGitRefreshFrames       = 120;
        constexpr int              kPalettePanelHeight     = 18;
        constexpr int              kHelpContentWidth       = 40;
        constexpr int              kHelpPanelWidth         = 52;
        constexpr int              kHelpPanelHeight        = 25;
        constexpr int              kPermissionInputLimit   = 200;
        constexpr int              kPermissionContentWidth = 50;
        constexpr int              kPermissionPanelWidth   = 60;
        constexpr int              kPermissionPanelHeight  = 18;
        constexpr int              kQuestionContentWidth   = 56;
        constexpr int              kQuestionPanelWidth     = 64;
        constexpr int              kQuestionPanelHeight    = 20;
        constexpr int              kSessionsContentWidth   = 64;
        constexpr int              kSessionsPathWidth      = 28;
        constexpr int              kSessionsPanelWidth     = 72;
        constexpr int              kSessionsPanelHeight    = 20;
        constexpr int              kRenameContentWidth     = 64;
        constexpr int              kRenamePanelWidth       = 72;
        constexpr int              kRenamePanelHeight      = 7;
        constexpr int              kModelsContentWidth     = 64;
        constexpr int              kModelsPanelWidth       = 72;
        constexpr int              kModelsPanelHeight      = 20;
        constexpr int              kThemesContentWidth     = 64;
        constexpr int              kThemesPanelWidth       = 72;
        constexpr int              kThemesPanelHeight      = 20;
        constexpr std::string_view kThemeStorageKey        = "tui.theme.v1";
        constexpr std::size_t      kModelBufferSize        = 1024;

        // A smooth braille spinner for the status bar. Ten frames keep the
        // motion continuous without the visible jump of the old `|/-\`.
        constexpr std::array<std::string_view, 10> kSpinnerFrames = {"⠋", "⠙", "⠹", "⠸", "⠼", "⠴", "⠦", "⠧", "⠇", "⠏"};

        // The first word of a command label, lowercased: "New session" -> "new",
        // "Clear transcript" -> "clear". Used as the `/slug` autocomplete token.
        std::string command_slug(std::string_view label) {
            auto const  end = label.find_first_of(" \t");
            std::string out(label.substr(0, end));
            for (char& character : out) {
                character = static_cast<char>(std::tolower(static_cast<std::uint8_t>(character)));
            }
            return out;
        }

        // Capitalize the first byte of a label so the badge reads "Build"
        // instead of the registry's lowercase "build".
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
            auto const total =
              usage.total_tokens != 0 ? usage.total_tokens : usage.prompt_tokens + usage.completion_tokens;
            if (total <= 0 && usage.prompt_tokens <= 0 && usage.completion_tokens <= 0) {
                return {};
            }
            std::string out = format_tokens(total) + " tok";
            if (usage.prompt_tokens > 0 || usage.completion_tokens > 0) {
                out += " (" + format_tokens(usage.prompt_tokens) + " in · " + format_tokens(usage.completion_tokens) +
                       " out)";
            }
            return out;
        }

        std::string response_footer(
          std::string_view        agent,
          std::string_view        model,
          std::int64_t            duration_ms,
          acp::token_usage const& usage) {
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
            std::string out;
            for (std::size_t index = 0; index < parts.size(); ++index) {
                if (index != 0) {
                    out += " · ";
                }
                out += parts.at(index);
            }
            return out;
        }

        // A compact age for the session list: "just now", "5m ago", "3h ago",
        // "2d ago", then an absolute date.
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

        // A history entry is shown on one row: keep its first line.
        std::string history_label(std::string const& text) {
            std::size_t const newline = text.find('\n');
            if (newline == std::string::npos) {
                return text;
            }
            return text.substr(0, newline) + " …";
        }

        // Clip a UTF-8 string to `columns` display columns, appending an ellipsis
        // when anything was dropped.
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

        // Drop trailing newlines so a streamed answer that ends with one does not
        // leave an empty line behind in the transcript.
        using dana::text::rstrip_newlines;

        // Append `text` clipped to `columns` display columns, so a single wide
        // span (a table row, a long word) can never spill past the block edge.
        void append_clipped(styled_line& row, std::string_view text, style const& text_style, int columns) {
            if (columns <= 0) {
                return;
            }
            if (visible_width(text) <= columns) {
                row.append(text, text_style);
                return;
            }
            std::string out;
            int         used = 0;
            for (char32_t const codepoint : decode_utf8(text)) {
                int const width = codepoint_width(codepoint);
                if (used + width > columns) {
                    break;
                }
                out  += encode_utf8(codepoint);
                used += width;
            }
            row.append(out, text_style);
        }

        // Clip a styled line to `columns` display columns while keeping each
        // span's style, appending an ellipsis when anything was dropped. Unlike
        // flattening to one plain span this preserves the agent badge color.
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

        // Append one line of a chat block: a colored bar in the first column, a
        // left inset, the content, and a fill to the right edge.
        void push_block_line(
          std::vector<styled_line>& out,
          styled_line const&        content,
          int                       width,
          style const&              background,
          style const&              bar,
          int                       inset,
          std::string_view          bar_glyph = "▌") {
            int const   inner = std::max(1, width - 1 - inset);
            styled_line row;
            row.append(bar_glyph, bar);
            row.append(std::string(static_cast<std::size_t>(inset), ' '), background);
            int used = 0;
            for (auto const& span : content.spans) {
                if (used >= inner) {
                    break;
                }
                // Keep an explicit span background (code blocks, inline code);
                // only fall back to the block background when the span has none.
                style span_style = span.st;
                if (span_style.bg.type == color::kind::def) {
                    span_style.bg = background.bg;
                }
                int const room = inner - used;
                append_clipped(row, span.text, span_style, room);
                used += std::min(visible_width(span.text), room);
            }
            int const fill = std::max(0, inner - used);
            row.append(std::string(static_cast<std::size_t>(fill), ' '), background);
            out.push_back(std::move(row));
        }

        void push_block(
          std::vector<styled_line>& out,
          std::vector<styled_line>  content,
          int                       width,
          style const&              background,
          style const&              bar,
          int                       inset,
          bool                      wrap_content = true,
          std::string_view          bar_glyph    = "▌") {
            int const inner = std::max(1, width - 1 - inset);
            if (wrap_content) {
                content = wrap_lines(content, inner);
            }
            push_block_line(out, styled_line{}, width, background, bar, inset, bar_glyph);
            for (auto const& line : content) {
                push_block_line(out, line, width, background, bar, inset, bar_glyph);
            }
            push_block_line(out, styled_line{}, width, background, bar, inset, bar_glyph);
        }

        // A wrapped line with a plain left inset and no block background. It is
        // indented past the bar column so it lines up with block content.
        void push_inset(
          std::vector<styled_line>& out,
          std::vector<styled_line>  content,
          int                       width,
          style const&              background,
          int                       inset,
          bool                      wrap_content = true) {
            int const inner = std::max(1, width - 1 - inset);
            if (wrap_content) {
                content = wrap_lines(content, inner);
            }
            for (auto const& line : content) {
                styled_line row;
                row.append(std::string(static_cast<std::size_t>(1 + inset), ' '), background);
                int used = 0;
                for (auto const& span : line.spans) {
                    if (used >= inner) {
                        break;
                    }
                    int const room = inner - used;
                    append_clipped(row, span.text, span.st, room);
                    used += std::min(visible_width(span.text), room);
                }
                out.push_back(std::move(row));
            }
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

        // Split composer text into the argument tokens the engine's chain parser
        // would see: whitespace separated, with single/double quotes grouping and
        // backslash escapes inside double quotes. Mirrors the ACP agent's own
        // tokenizer so the `prior` arguments handed to `--complete-line` line up
        // with the run the user is about to submit.
        std::vector<std::string> chain_tokens(std::string_view text) {
            std::vector<std::string> tokens;
            std::string              current;
            bool                     in_single = false;
            bool                     in_double = false;
            bool                     escaped   = false;
            bool                     have      = false;
            auto const               flush     = [&] {
                if (have) {
                    tokens.push_back(std::move(current));
                    current.clear();
                    have = false;
                }
            };
            for (char const character : text) {
                if (escaped) {
                    current += character;
                    escaped  = false;
                    have     = true;
                    continue;
                }
                if (in_double && character == '\\') {
                    escaped = true;
                    continue;
                }
                if (!in_double && character == '\'') {
                    in_single = !in_single;
                    have      = true;
                    continue;
                }
                if (!in_single && character == '"') {
                    in_double = !in_double;
                    have      = true;
                    continue;
                }
                if (!in_single && !in_double && std::isspace(static_cast<std::uint8_t>(character)) != 0) {
                    flush();
                    continue;
                }
                current += character;
                have     = true;
            }
            flush();
            return tokens;
        }

        struct chain_token {
            std::string text;
            bool        quoted = false;
        };

        std::vector<chain_token> chain_tokens_quoted(std::string_view text) {
            std::vector<chain_token> tokens;
            std::string              current;
            bool                     in_single = false;
            bool                     in_double = false;
            bool                     escaped   = false;
            bool                     have      = false;
            bool                     quoted    = false;
            auto const               flush     = [&] {
                if (have) {
                    tokens.push_back(chain_token{.text = std::move(current), .quoted = quoted});
                    current.clear();
                    have   = false;
                    quoted = false;
                }
            };
            for (char const character : text) {
                if (escaped) {
                    current += character;
                    escaped  = false;
                    have     = true;
                    continue;
                }
                if (in_double && character == '\\') {
                    escaped = true;
                    continue;
                }
                if (!in_double && character == '\'') {
                    in_single = !in_single;
                    have      = true;
                    quoted    = true;
                    continue;
                }
                if (!in_single && character == '"') {
                    in_double = !in_double;
                    have      = true;
                    quoted    = true;
                    continue;
                }
                if (!in_single && !in_double && std::isspace(static_cast<std::uint8_t>(character)) != 0) {
                    flush();
                    continue;
                }
                current += character;
                have     = true;
            }
            flush();
            return tokens;
        }

        // Split the accumulated script into logical lines, keeping newlines that
        // occur inside quoted operands. A multiline note is stored as one
        // `.note "..."` command even though its text contains newlines; splitting
        // naively would leave the closing quote as a separate bogus line.
        std::vector<std::string> split_script_lines(std::string_view script) {
            std::vector<std::string> lines;
            std::string              current;
            bool                     in_single = false;
            bool                     in_double = false;
            bool                     escaped   = false;
            for (char const character : script) {
                if (escaped) {
                    current += character;
                    escaped  = false;
                    continue;
                }
                if (in_double && character == '\\') {
                    current += character;
                    escaped  = true;
                    continue;
                }
                if (!in_double && character == '\'') {
                    in_single  = !in_single;
                    current   += character;
                    continue;
                }
                if (!in_single && character == '"') {
                    in_double  = !in_double;
                    current   += character;
                    continue;
                }
                if (!in_single && !in_double && character == '\n') {
                    lines.push_back(std::move(current));
                    current.clear();
                    continue;
                }
                current += character;
            }
            if (!current.empty()) {
                lines.push_back(std::move(current));
            }
            return lines;
        }

        // A bare message is stored as `.note "..."`; the TUI shows the note text
        // itself rather than the wrapper. Return the content for a pure `.note`
        // invocation, or nullopt for a real chain line (or an empty note).
        // `!cmd` is a composer shortcut for `.cli cmd`. The expanded form is
        // what the input box shows and what the chain receives.
        std::string bang_to_cli(std::string_view text) {
            if (text.empty() || text.front() != '!') {
                return std::string(text);
            }
            std::string_view const rest = text.substr(1);
            if (!rest.empty() && (rest.front() == ' ' || rest.front() == '\t')) {
                return ".cli" + std::string(rest);
            }
            return ".cli " + std::string(rest);
        }

        // The redaction legend is for the model; the local TUI shows the output
        // itself without the long note prepended.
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

        std::optional<std::string> note_content(std::string_view text) {
            auto const tokens = chain_tokens_quoted(text);
            if (tokens.empty() || tokens.front().text != ".note") {
                return std::nullopt;
            }
            std::vector<std::string> parts;
            for (std::size_t index = 1; index < tokens.size(); ++index) {
                auto const& token = tokens.at(index);
                if (!token.quoted) {
                    if (token.text == "--prepend" || token.text == "-p") {
                        continue;
                    }
                    if (token.text == "--head") {
                        if (index + 1 < tokens.size()) {
                            ++index;
                        }
                        continue;
                    }
                    if (!token.text.empty() && token.text.front() == '.') {
                        return std::nullopt;
                    }
                }
                parts.push_back(token.text);
            }
            if (parts.empty()) {
                return std::nullopt;
            }
            std::string out;
            for (auto const& part : parts) {
                if (!out.empty()) {
                    out += ' ';
                }
                out += part;
            }
            return out;
        }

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

        // Base64 for the OSC 52 clipboard escape. The TUI deliberately does not
        // link the engine's clipboard helper, so it lets the terminal own the
        // selection (which also works over SSH).
        std::string base64_encode(std::string_view data) {
            static constexpr std::string_view alphabet =
              "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
            std::string out;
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
                std::uint32_t const value =
                  static_cast<std::uint32_t>(static_cast<std::uint8_t>(data.at(index))) << 16U;
                out += alphabet.at((value >> kBase64ShiftHigh) & kBase64IndexMask);
                out += alphabet.at((value >> kBase64ShiftMid) & kBase64IndexMask);
                out += "==";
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
        // probe for an unused color when two names collide.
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

        // A stable color for a tool name in script text. A distinct salt keeps
        // it from mirroring the agent badge palette.
        [[nodiscard]] color tool_color_for(std::string_view name) {
            return hashed_agent_color(name, 1U);
        }

        // Colour `.tool` tokens in a composer/script line while preserving every
        // byte and span width so wrapping and cursor placement stay unchanged.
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

        // The badge color for an agent. Presentation lives in the client, so the
        // registry carries no style token: the built-ins get a hand-picked color
        // and anything else gets a stable mid-tone derived from its name.
        [[nodiscard]] color agent_color_for(std::string_view const name) noexcept {
            for (auto const& item : kAgentPalette) {
                if (item.name == name) {
                    return color::rgb(item.red, item.green, item.blue);
                }
            }
            return hashed_agent_color(name, 0U);
        }

        // Derive a color that is not already in `used`, probing with a salt so
        // every advertised agent gets a distinct badge.
        [[nodiscard]] color unique_agent_color(std::string_view name, std::vector<color> const& used) {
            for (std::uint32_t salt = 0; salt < 1024U; ++salt) {
                color const candidate = hashed_agent_color(name, salt);
                if (std::ranges::find(used, candidate) == used.end()) {
                    return candidate;
                }
            }
            return hashed_agent_color(name, static_cast<std::uint32_t>(used.size()));
        }

        // Slice a UTF-8 string by display columns: [start, end). A wide glyph is
        // kept when any of its cells falls inside the range.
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

        // A `.read` listing is a header followed by `N: content` rows. Markdown
        // would join those rows into one paragraph, so detect the shape and
        // render the body preformatted instead.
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

        // How many source lines of a `.read` body stay visible while folded.
        constexpr std::size_t kOutputFoldPreview = 8;

        struct output_render {
            std::vector<styled_line> lines;
            bool                     foldable     = false;
            int                      header_lines = 0;
        };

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
                out.lines.push_back(
                  make_line("… " + std::to_string(body_lines - limit) + " more line(s) · click to expand",
                            markdown.code_fence));
            }
            return out;
        }

        // Fold a rendered output body to its preview when the tool asked for it
        // (`.read`, `.skill`, read-only `.cli`). A listing that already folded
        // itself keeps its own header target.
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

        /// Command output (`.list`, `.cli`, ...) is not AI prose.
        /// Tab-separated rows (what `prompt list` prints when piped) become a two-column table
        /// with wrapped descriptions; a numbered listing keeps its line breaks; anything else is rendered as Markdown.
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

    } // namespace

    app::app(terminal_session& term, acp::client& client, app_options options)
      : term_(&term),
        client_(&client),
        options_(std::move(options)),
        theme_(make_theme()) {
        provider_ = options_.provider;
        model_    = options_.model;
        agent_    = options_.agent;
        if (!options_.theme.empty() && has_theme(options_.theme)) {
            theme_name_ = options_.theme;
        }
        theme_  = make_theme(theme_name_);
        // Seed the agent list so the selector works before `initialize` (and in
        // tests, which construct the app without spawning the engine). The ACP
        // replaces this with its registry in `start`.
        agents_ = {
          {.name = "plain", .title = "plain",                      .description = "One turn, no tools"},
          { .name = "plan",  .title = "plan",                .description = "Read-only planning agent"},
          {.name = "build", .title = "build", .description = "Full coding agent with read/write tools"},
        };
        update_agent_index();
        assign_agent_colors();
        commands_.push_back(command{
          .label = "New session",
          .hint  = "Ctrl+N",
          .action =
            [this] {
                new_session();
            },
        });
        commands_.push_back(command{
          .label = "Close session",
          .hint  = "Ctrl+W",
          .action =
            [this] {
                close_tab(active_tab_);
            },
        });
        commands_.push_back(command{
          .label = "Next tab",
          .hint  = "Ctrl+Tab",
          .action =
            [this] {
                next_tab();
            },
        });
        commands_.push_back(command{
          .label = "Previous tab",
          .hint  = "Ctrl+Shift+Tab",
          .action =
            [this] {
                previous_tab();
            },
        });
        commands_.push_back(command{
          .label = "Sessions",
          .hint  = "Ctrl+O",
          .action =
            [this] {
                open_sessions();
            },
        });
        commands_.push_back(command{
          .label = "Rename session",
          .hint  = "edit title",
          .action =
            [this] {
                open_rename();
            },
        });
        commands_.push_back(command{
          .label = "Model",
          .hint  = "Ctrl+M",
          .action =
            [this] {
                open_models();
            },
        });
        commands_.push_back(command{
          .label = "Agent",
          .hint  = "Shift+Tab",
          .action =
            [this] {
                cycle_agent();
            },
        });
        commands_.push_back(command{
          .label = "Theme",
          .hint  = "choose color theme",
          .action =
            [this] {
                open_themes();
            },
        });
        commands_.push_back(command{
          .label = "Help",
          .hint  = "?",
          .action =
            [this] {
                open_help();
            },
        });
        commands_.push_back(command{
          .label = "Clear transcript",
          .hint  = "Ctrl+L",
          .action =
            [this] {
                // Clearing is durable: reset the agent's chain state and
                // drop the stored session so reopening the TUI starts clean.
                clear_active_session();
            },
        });
        commands_.push_back(command{
          .label = "Toggle folds",
          .hint  = "Ctrl+E",
          .action =
            [this] {
                toggle_all_folds();
            },
        });
        commands_.push_back(command{
          .label = "Cancel turn",
          .hint  = "Ctrl+C / Esc Esc",
          .action =
            [this] {
                if (busy_ && !session_id_.empty()) {
                    std::string error;
                    (void) client_->cancel(session_id_, error);
                }
            },
        });
        commands_.push_back(command{
          .label = "Mouse capture",
          .hint  = "wheel + drag-select",
          .action =
            [this] {
                mouse_ = !mouse_;
                term_->set_mouse(mouse_);
                status_ = mouse_ ? "mouse capture on · wheel scrolls, drag selects + copies"
                                 : "mouse capture off · native selection works";
            },
        });
        commands_.push_back(command{
          .label = "Quit",
          .hint  = "Ctrl+D",
          .action =
            [this] {
                quit_ = true;
            },
        });
    }

    bool app::start(std::string& error) {
        // The engine advertises its agents in `initialize`; pick them up before
        // the first render so Shift+Tab cycles the real registry.
        refresh_agents();

        // Command history is derived from the stored turns, so there is no
        // separate history file to load or save.
        load_history();

        // A --theme flag wins over the persisted selection; otherwise restore
        // the last theme picked live in the Theme overlay.
        if (options_.theme.empty()) {
            std::string theme_error;
            auto const  stored = state::kv_get(kThemeStorageKey, theme_error);
            if (stored && has_theme(*stored)) {
                theme_name_ = *stored;
                theme_      = make_theme(theme_name_);
            }
        }

        // Older sessions predate deterministic titles; derive them from the
        // first stored user message once at startup.
        std::string title_error;
        (void) state::backfill_titles(title_error);
        (void) state::remove_empty_sessions(title_error);

        client_->set_on_update([this](acp::update const& update) {
            on_update(update);
        });
        client_->set_on_permission([this](acp::permission_request const& request) {
            on_permission(request);
        });
        client_->set_on_question([this](acp::question_request const& request) {
            on_question(request);
        });
        client_->set_on_prompt_done([this](bool success, std::string const& reason, std::string const& message) {
            on_prompt_done(success, reason, message);
        });
        client_->set_on_log([this](std::string_view text) {
            on_log(text);
        });

        restore_workspace();
        if (tabs_.empty()) {
            std::string resolved_model;
            auto const  identifier = client_->new_session(options_.cwd, error, agent_, &resolved_model, true);
            if (!identifier) {
                add_entry(entry_kind::error, error);
                status_ = "no session";
                return true;
            }
            if (!provider_.empty() && !resolved_model.empty()) {
                model_ = resolved_model;
            }
            session_id_ = *identifier;
            session_title_.clear();
            tab value;
            value.session_id = *identifier;
            value.agent      = agent_;
            value.model      = model_;
            value.live       = true;
            tabs_.push_back(std::move(value));
            active_tab_   = 0;
            needs_resume_ = false;
            persist_workspace();
        }

        // Mouse reporting drives wheel scrolling and in-app drag selection; the
        // palette can turn capture off to fall back to the terminal's own
        // selection.
        term_->set_mouse(mouse_);

        add_entry(entry_kind::info, "");
        status_.clear();
        return true;
    }

    void app::shutdown() {
        if (session_id_.empty()) {
            return;
        }
        std::string error;
        if (busy_) {
            // The agent is inside a prompt request and cannot answer
            // `session/close` until the turn finishes. Ask it to cancel and let
            // `client::stop` reap the process instead of blocking the exit.
            (void) client_->cancel(session_id_, error);
            return;
        }
        (void) client_->close_session(session_id_, error);
    }

    void app::seed_demo() {
        add_entry(entry_kind::info, "Dana TUI — snapshot mode.");
        add_entry(entry_kind::user, "Show me how the transcript renders.");
        add_entry(
          entry_kind::assistant,
          "# Markdown\n"
          "Here is a **styled** answer with `inline code`, a [link](https://example.com), and a list:\n"
          "- first item\n"
          "- second item\n"
          "1. ordered\n"
          "- [x] done\n"
          "> quoted text\n"
          "\n"
          "| name | value |\n"
          "| --- | ---: |\n"
          "| alpha | 1 |\n"
          "| beta | 2 |\n"
          "\n"
          "```cpp\n"
          "int main() { return 0; }\n"
          "```\n"
          "The renderer wraps long lines, dims reasoning, and keeps tool calls compact.");
        add_entry(entry_kind::tool, {}, "read app/prompt/main.cpp", "completed", "demo-tool");
        add_entry(entry_kind::output,
                  "acp\tConnect to an external ACP agent, run a prompt, and stream its updates.\n"
                  "agents\tFind and embed agent instruction files from the Git root.\n"
                  "\n2 prompts\n");
        add_entry(entry_kind::thought, "Considering the layout before drawing it.");
        status_ = "ready";
    }

    void app::add_entry(
      entry_kind  kind,
      std::string text,
      std::string title,
      std::string status,
      std::string identifier,
      bool        plain,
      bool        folded) {
        entry value;
        value.kind   = kind;
        value.text   = std::move(text);
        value.title  = std::move(title);
        value.status = std::move(status);
        value.id     = std::move(identifier);
        value.plain  = plain;
        value.folded = folded;
        transcript_.push_back(std::move(value));
    }

    app::entry* app::find_entry(std::string_view identifier) {
        for (auto& iter : std::views::reverse(transcript_)) {
            if (iter.id == identifier) {
                return &iter;
            }
        }
        return nullptr;
    }

    void app::clear_transcript() {
        transcript_.clear();
        message_index_.clear();
        thought_index_.clear();
        script_.clear();
        scroll_ = 0;
    }

    void app::clear_active_session() {
        if (!busy_ && !session_id_.empty()) {
            std::string error;
            if (client_->reset_session(session_id_, error)) {
                // The agent kept the session live and reset it in place, so the
                // next prompt must not try to resume it from the store: reset
                // dropped the stored row (empty record), which would make
                // `session/resume` fail with "session not found".
                needs_resume_ = false;
                if (active_tab_ >= 0 && std::cmp_less(active_tab_, tabs_.size())) {
                    tabs_.at(static_cast<std::size_t>(active_tab_)).live = true;
                }
            } else {
                // The agent may not hold this session yet (a restored tab that
                // was never resumed). Drop the stored row directly and start a
                // fresh session so the next prompt does not replay old history.
                (void) state::remove_session(session_id_, error);
                if (client_->alive()) {
                    std::string resolved_model;
                    if (auto const fresh = client_->new_session(options_.cwd, error, agent_, &resolved_model)) {
                        session_id_   = *fresh;
                        needs_resume_ = false;
                        if (!provider_.empty() && !resolved_model.empty()) {
                            model_ = resolved_model;
                        }
                        if (active_tab_ >= 0 && std::cmp_less(active_tab_, tabs_.size())) {
                            tabs_.at(static_cast<std::size_t>(active_tab_)).session_id = session_id_;
                            tabs_.at(static_cast<std::size_t>(active_tab_)).model      = model_;
                            tabs_.at(static_cast<std::size_t>(active_tab_)).live       = true;
                        }
                    }
                }
            }
        }
        clear_transcript();
        session_title_.clear();
        if (provider_.empty()) {
            model_.clear();
        }
        input_tokens_   = 0;
        output_tokens_  = 0;
        total_tokens_   = 0;
        context_tokens_ = 0;
        context_limit_  = 0;
        if (active_tab_ >= 0 && std::cmp_less(active_tab_, tabs_.size())) {
            tab& value = tabs_.at(static_cast<std::size_t>(active_tab_));
            value.title.clear();
            value.transcript.clear();
            value.scroll         = 0;
            value.model          = model_;
            value.input_tokens   = 0;
            value.output_tokens  = 0;
            value.total_tokens   = 0;
            value.context_tokens = 0;
            value.context_limit  = 0;
        }
        persist_workspace();
        status_ = "cleared";
    }

    void app::toggle_entry(std::size_t index) {
        if (index >= transcript_.size()) {
            return;
        }
        transcript_.at(index).expanded = !transcript_.at(index).expanded;
        redraw_                        = true;
    }

    void app::toggle_all_folds() {
        if (preview_active_) {
            return;
        }
        std::vector<std::size_t> targets;
        for (auto const& hit : last_line_hits_) {
            if (!hit.fold_header || hit.entry < 0) {
                continue;
            }
            auto const index = static_cast<std::size_t>(hit.entry);
            if (std::ranges::find(targets, index) == targets.end()) {
                targets.push_back(index);
            }
        }
        if (targets.empty()) {
            return;
        }
        bool const any_collapsed = std::ranges::any_of(targets, [this](std::size_t index) {
            return index < transcript_.size() && !transcript_.at(index).expanded;
        });
        for (std::size_t const index : targets) {
            if (index < transcript_.size()) {
                transcript_.at(index).expanded = any_collapsed;
            }
        }
        redraw_ = true;
    }

    int app::fold_target_at(int screen_y) const {
        if (preview_active_ || screen_y < last_body_top_ || screen_y >= last_body_top_ + last_body_height_) {
            return -1;
        }
        int const index = last_transcript_start_ + (screen_y - last_body_top_);
        if (index < 0 || std::cmp_greater_equal(index, last_line_hits_.size())) {
            return -1;
        }
        auto const& hit = last_line_hits_.at(static_cast<std::size_t>(index));
        return hit.fold_header ? hit.entry : -1;
    }

    void app::load_files() {
        if (files_loaded_) {
            return;
        }
        files_loaded_ = true;

        namespace fs = std::filesystem;
        std::error_code error_code;
        fs::path const  root = fs::current_path(error_code);
        if (error_code) {
            return;
        }

        constexpr std::size_t kMaxFiles = 2000;
        constexpr int         kMaxDepth = 6;

        std::vector<std::pair<fs::path, int>> queue;
        queue.emplace_back(root, 0);
        std::vector<std::string> out;

        while (!queue.empty() && out.size() < kMaxFiles) {
            auto [dir, depth] = std::move(queue.back());
            queue.pop_back();

            std::error_code              dir_ec;
            fs::directory_iterator const iter(dir, fs::directory_options::skip_permission_denied, dir_ec);
            if (dir_ec) {
                continue;
            }
            for (auto const& item : iter) {
                std::error_code   entry_ec;
                std::string const name = item.path().filename().string();
                if (item.is_directory(entry_ec)) {
                    if (name == ".git" || name == "build" || name == "build-debug" || name == "node_modules" ||
                        name == ".cache" || name == "target" || name == ".tmp")
                    {
                        continue;
                    }
                    if (depth < kMaxDepth) {
                        queue.emplace_back(item.path(), depth + 1);
                    }
                    continue;
                }
                if (!item.is_regular_file(entry_ec)) {
                    continue;
                }
                std::error_code rel_ec;
                auto const      rel = fs::relative(item.path(), root, rel_ec);
                if (rel_ec) {
                    continue;
                }
                out.push_back(rel.generic_string());
                if (out.size() >= kMaxFiles) {
                    break;
                }
            }
        }

        std::ranges::sort(out);
        files_ = std::move(out);
    }

    void app::load_line_completions(std::string_view current, std::vector<std::string> const& prior) {
        // Chain completion is answered by the engine's whole-line mode, the same
        // `prompt --complete-line` the shell calls. Prompt names, a prompt's own
        // flags and its positional operands (skills, files, …) all come from one
        // place, so the TUI and the shell can never drift apart. The TUI has no
        // engine headers, so it asks the binary.
        std::string cmdline = shell_quote(acp::find_prompt_binary()) + " --complete-line " + shell_quote(current);
        for (auto const& token : prior) {
            cmdline += ' ';
            cmdline += shell_quote(token);
        }
        cmdline += " 2>/dev/null";

        // NOLINTNEXTLINE(bugprone-command-processor, cert-env33-c)
        std::FILE* const pipe = ::popen(cmdline.c_str(), "r");
        if (pipe == nullptr) {
            return;
        }

        std::array<char, kCompletionBufferSize> buffer{};
        while (std::fgets(buffer.data(), static_cast<int>(buffer.size()), pipe) != nullptr) {
            std::string line(buffer.data());
            while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) {
                line.pop_back();
            }
            std::size_t const separator   = line.find('\t');
            std::string       value       = separator == std::string::npos ? line : line.substr(0, separator);
            auto const        description = separator == std::string::npos ? std::string{} : line.substr(separator + 1);
            if (value.empty()) {
                continue;
            }
            completions_.push_back(completion_item{
              .label  = std::move(value),
              .detail = clip_to_width(description, kCompletionDetailWidth),
              .insert = {},
            });
            completions_.back().insert = completions_.back().label;
        }
        (void) ::pclose(pipe);

        if (!completions_.empty()) {
            completion_source_ = completion_source::line;
            if (!current.empty() && current.front() == '.') {
                completion_title_ = "prompts";
            } else if (!current.empty() && (current.front() == '+' || current.front() == '-')) {
                completion_title_ = "options";
            } else {
                completion_title_ = "arguments";
            }
        }
    }

    void app::refresh_completions() {
        completions_.clear();
        completion_source_ = completion_source::none;
        completion_title_.clear();
        completion_index_ = 0;

        std::string const& text   = composer_.text();
        std::size_t const  cursor = composer_.cursor();
        if (cursor > text.size() || cursor == 0) {
            return;
        }

        // The token under the cursor: everything between the surrounding
        // whitespace, so accepting a completion replaces the whole word.
        std::size_t start = cursor;
        while (start > 0) {
            char const character = text.at(start - 1);
            if (character == ' ' || character == '\t' || character == '\n' || character == '\r') {
                break;
            }
            --start;
        }
        std::size_t end = cursor;
        while (end < text.size()) {
            char const character = text.at(end);
            if (character == ' ' || character == '\t' || character == '\n' || character == '\r') {
                break;
            }
            ++end;
        }

        completion_start_ = start;
        completion_end_   = end;

        std::string const token = text.substr(start, cursor - start);

        if (!token.empty() && token.front() == '/') {
            // Slash commands only make sense at the start of a line.
            std::size_t pos = start;
            while (pos > 0 && (text.at(pos - 1) == ' ' || text.at(pos - 1) == '\t')) {
                --pos;
            }
            bool const line_start = pos == 0 || text.at(pos - 1) == '\n';
            if (!line_start) {
                return;
            }

            completion_source_                                 = completion_source::command;
            completion_title_                                  = "commands";
            std::string const                            query = token.substr(1);
            std::vector<std::pair<int, completion_item>> ranked;
            for (auto const& cmd : commands_) {
                std::string const slug   = command_slug(cmd.label);
                auto const        result = fuzzy_match(slug, query);
                if (result.matched) {
                    ranked.emplace_back(result.score,
                                        completion_item{.label = cmd.label, .detail = cmd.hint, .insert = "/" + slug});
                }
            }
            std::ranges::sort(ranked, [](auto const& lhs, auto const& rhs) {
                return lhs.first > rhs.first;
            });
            for (auto const& [score, item] : ranked) {
                (void) score;
                completions_.push_back(item);
                if (completions_.size() >= kMaxCompletions) {
                    break;
                }
            }
            return;
        }

        if (!token.empty() && token.front() == '@') {
            // `@file` is a TUI affordance, not part of the chain grammar.
            load_files();
            completion_source_                                 = completion_source::file;
            completion_title_                                  = "files";
            std::string const                            query = token.substr(1);
            std::vector<std::pair<int, completion_item>> ranked;
            for (auto const& file : files_) {
                auto const result = fuzzy_match(file, query);
                if (result.matched) {
                    ranked.emplace_back(result.score,
                                        completion_item{.label = file, .detail = {}, .insert = "@" + file});
                }
            }
            std::ranges::sort(ranked, [](auto const& lhs, auto const& rhs) {
                return lhs.first > rhs.first;
            });
            for (auto const& [score, item] : ranked) {
                (void) score;
                completions_.push_back(item);
                if (completions_.size() >= kMaxCompletions) {
                    break;
                }
            }
            return;
        }

        // Provider mode composes a chat message, not a chain: only the TUI's own
        // `/command` and `@file` shortcuts apply.
        if (!provider_.empty()) {
            return;
        }

        // Every other position is a chain position. Hand the engine the tokens
        // typed before the cursor and let it decide whether this is a step name,
        // a flag or an operand of the open prompt — exactly as the shell does.
        std::vector<std::string> const prior = chain_tokens(std::string_view(text).substr(0, start));

        // Only ask the engine when the line really is a chain. Spawning it for
        // every keystroke of an ordinary note would make the composer lag; an
        // explicit step (`.name`/`-name`) or a flag/step token is the signal.
        bool const chain_position =
          (!token.empty() && (token.front() == '.' || token.front() == '-' || token.front() == '+')) ||
          (!prior.empty() && !prior.front().empty() && (prior.front().front() == '.' || prior.front().front() == '-'));
        if (!chain_position) {
            return;
        }

        load_line_completions(token, prior);

        if (completions_.empty()) {
            completion_source_ = completion_source::none;
            completion_title_.clear();
        }
    }

    void app::apply_completion() {
        if (completions_.empty()) {
            return;
        }
        int const   index  = std::clamp(completion_index_, 0, static_cast<int>(completions_.size()) - 1);
        std::string insert = completions_.at(static_cast<std::size_t>(index)).insert;
        if (completion_source_ == completion_source::command || completion_source_ == completion_source::line) {
            // A directory candidate keeps the path open for the next segment.
            bool const directory = completion_source_ == completion_source::line &&
                                   completions_.at(static_cast<std::size_t>(index)).detail == "directory";
            if (!directory) {
                insert += ' ';
            }
        }
        composer_.replace_range(completion_start_, completion_end_, insert);
        dismiss_completions();
    }

    void app::dismiss_completions() {
        completions_.clear();
        completion_source_ = completion_source::none;
        completion_title_.clear();
        completion_index_ = 0;
    }

    bool app::handle_key(key_event const& event) {
        if (event.kind == key_kind::resize) {
            return true;
        }
        // The double-Esc interrupt only counts consecutive presses.
        if (event.kind != key_kind::escape) {
            escape_pending_ = false;
        }
        // Ctrl+Tab / Ctrl+Shift+Tab switch tabs globally. Permission and
        // question overlays belong to the current session, and rename edits
        // the current title, so those keep their own key handling.
        bool const ctrl = (event.mods & mod_ctrl) != 0;
        if (ctrl && (event.kind == key_kind::tab || event.kind == key_kind::backtab) &&
            overlay_ != overlay::permission && overlay_ != overlay::question && overlay_ != overlay::rename)
        {
            if (overlay_ == overlay::sessions) {
                clear_preview();
            }
            overlay_ = overlay::none;
            if (event.kind == key_kind::tab) {
                next_tab();
            } else {
                previous_tab();
            }
            return true;
        }
        if (overlay_ != overlay::none) {
            return handle_overlay_key(event);
        }
        return handle_chat_key(event);
    }

    bool app::handle_overlay_key(key_event const& event) {
        if (event.kind == key_kind::escape) {
            if (overlay_ == overlay::question && question_typing_) {
                question_typing_ = false;
                question_input_.clear();
                return true;
            }
            if (overlay_ == overlay::permission && has_permission_) {
                client_->respond_permission(permission_.id, "reject-once");
                has_permission_ = false;
            }
            if (overlay_ == overlay::question && has_question_) {
                client_->cancel_question(question_.id);
                has_question_ = false;
            }
            if (overlay_ == overlay::themes) {
                apply_theme(theme_before_overlay_, false);
            }
            clear_preview();
            overlay_ = overlay::none;
            return true;
        }

        switch (overlay_) {
            case overlay::palette: {
                if (event.kind == key_kind::up) {
                    palette_index_ = std::max(0, palette_index_ - 1);
                    return true;
                }
                if (event.kind == key_kind::down) {
                    palette_index_ += 1;
                    return true;
                }
                if (event.kind == key_kind::enter) {
                    auto const items = filtered_commands();
                    if (!items.empty() && palette_index_ >= 0 && std::cmp_less(palette_index_, items.size())) {
                        auto const action = items.at(static_cast<std::size_t>(palette_index_)).action;
                        overlay_          = overlay::none;
                        if (action) {
                            action();
                        }
                    }
                    return true;
                }
                if (event.kind == key_kind::backspace) {
                    if (!palette_query_.empty()) {
                        palette_query_.pop_back();
                        palette_index_ = 0;
                    }
                    return true;
                }
                if (event.kind == key_kind::character && event.mods == 0) {
                    palette_query_ += encode_utf8(event.ch);
                    palette_index_  = 0;
                    return true;
                }
                return true;
            }
            case overlay::help:
                if (event.kind == key_kind::character && event.ch == U'?') {
                    overlay_ = overlay::none;
                }
                return true;
            case overlay::permission: {
                if (event.kind == key_kind::up) {
                    overlay_index_ = std::max(0, overlay_index_ - 1);
                    return true;
                }
                if (event.kind == key_kind::down) {
                    overlay_index_ += 1;
                    return true;
                }
                if (event.kind == key_kind::enter) {
                    if (has_permission_ && overlay_index_ >= 0 &&
                        std::cmp_less(overlay_index_, permission_.options.size()))
                    {
                        auto const option = permission_.options.at(static_cast<std::size_t>(overlay_index_)).id;
                        client_->respond_permission(permission_.id, option);
                        has_permission_ = false;
                        overlay_        = overlay::none;
                    }
                    return true;
                }
                return true;
            }
            case overlay::question: {
                if (!has_question_ || question_index_ < 0 ||
                    std::cmp_greater_equal(question_index_, question_.items.size()))
                {
                    return true;
                }
                auto const& item = question_.items.at(static_cast<std::size_t>(question_index_));
                int const   rows = static_cast<int>(item.options.size()) + (item.multiple ? 1 : 0) + 1;

                if (question_typing_) {
                    if (event.kind == key_kind::enter) {
                        question_custom_.at(static_cast<std::size_t>(question_index_)) = question_input_.text();
                        question_typing_                                               = false;
                        question_input_.clear();
                        advance_question();
                        return true;
                    }
                    if (event.kind == key_kind::backspace) {
                        if ((event.mods & (mod_alt | mod_ctrl)) != 0) {
                            (void) question_input_.backspace_word();
                        } else {
                            (void) question_input_.backspace();
                        }
                        return true;
                    }
                    if (event.kind == key_kind::left) {
                        question_input_.move_left();
                        return true;
                    }
                    if (event.kind == key_kind::right) {
                        question_input_.move_right();
                        return true;
                    }
                    if (event.kind == key_kind::home) {
                        question_input_.home();
                        return true;
                    }
                    if (event.kind == key_kind::end) {
                        question_input_.end();
                        return true;
                    }
                    if (event.kind == key_kind::character && event.mods == 0) {
                        question_input_.insert(encode_utf8(event.ch));
                        return true;
                    }
                    return true;
                }

                if (event.kind == key_kind::up) {
                    question_cursor_ = std::max(0, question_cursor_ - 1);
                    return true;
                }
                if (event.kind == key_kind::down) {
                    question_cursor_ = std::min(rows - 1, question_cursor_ + 1);
                    return true;
                }
                if (event.kind == key_kind::enter) {
                    answer_question_option(question_cursor_);
                    return true;
                }
                return true;
            }
            case overlay::sessions: {
                if (event.kind == key_kind::up) {
                    overlay_index_ = std::max(0, overlay_index_ - 1);
                    if (!sessions_.empty()) {
                        preview_session(sessions_.at(static_cast<std::size_t>(overlay_index_)).id);
                    }
                    return true;
                }
                if (event.kind == key_kind::down) {
                    overlay_index_ = std::min(std::max(0, static_cast<int>(sessions_.size()) - 1), overlay_index_ + 1);
                    if (!sessions_.empty()) {
                        preview_session(sessions_.at(static_cast<std::size_t>(overlay_index_)).id);
                    }
                    return true;
                }
                if (event.kind == key_kind::character && event.ch == U'n') {
                    overlay_ = overlay::none;
                    clear_preview();
                    new_session();
                    return true;
                }
                if (event.kind == key_kind::character && event.ch == U'r') {
                    if (!busy_ && overlay_index_ >= 0 && std::cmp_less(overlay_index_, sessions_.size())) {
                        auto const identifier = sessions_.at(static_cast<std::size_t>(overlay_index_)).id;
                        overlay_              = overlay::none;
                        clear_preview();
                        load_session(identifier);
                        open_rename();
                    }
                    return true;
                }
                if (event.kind == key_kind::enter) {
                    if (overlay_index_ >= 0 && std::cmp_less(overlay_index_, sessions_.size())) {
                        auto const identifier = sessions_.at(static_cast<std::size_t>(overlay_index_)).id;
                        overlay_              = overlay::none;
                        clear_preview();
                        load_session(identifier);
                    }
                    return true;
                }
                return true;
            }
            case overlay::models: {
                if (event.kind == key_kind::up) {
                    overlay_index_ = std::max(0, overlay_index_ - 1);
                    return true;
                }
                if (event.kind == key_kind::down) {
                    overlay_index_ += 1;
                    return true;
                }
                if (event.kind == key_kind::enter) {
                    if (overlay_index_ >= 0 && std::cmp_less(overlay_index_, models_.size())) {
                        auto const model = models_.at(static_cast<std::size_t>(overlay_index_));
                        overlay_         = overlay::none;
                        restart_agent(model);
                    }
                    return true;
                }
                return true;
            }
            case overlay::themes: {
                auto const& themes = all_themes();
                auto const  count  = static_cast<int>(themes.size());
                if (event.kind == key_kind::up) {
                    overlay_index_ = std::max(0, overlay_index_ - 1);
                    if (overlay_index_ < count) {
                        apply_theme(themes.at(static_cast<std::size_t>(overlay_index_)).name, false);
                    }
                    return true;
                }
                if (event.kind == key_kind::down) {
                    overlay_index_ = std::min(count - 1, overlay_index_ + 1);
                    if (overlay_index_ >= 0 && overlay_index_ < count) {
                        apply_theme(themes.at(static_cast<std::size_t>(overlay_index_)).name, false);
                    }
                    return true;
                }
                if (event.kind == key_kind::enter) {
                    if (overlay_index_ >= 0 && overlay_index_ < count) {
                        apply_theme(themes.at(static_cast<std::size_t>(overlay_index_)).name, true);
                        status_ = "theme: " + theme_name_;
                    }
                    overlay_ = overlay::none;
                    return true;
                }
                return true;
            }
            case overlay::rename: {
                if (event.kind == key_kind::enter) {
                    commit_rename();
                    return true;
                }
                if (event.kind == key_kind::backspace) {
                    if ((event.mods & (mod_alt | mod_ctrl)) != 0) {
                        rename_.backspace_word();
                    } else {
                        rename_.backspace();
                    }
                    return true;
                }
                if (event.kind == key_kind::del) {
                    rename_.delete_forward();
                    return true;
                }
                if (event.kind == key_kind::left) {
                    rename_.move_left((event.mods & mod_ctrl) != 0);
                    return true;
                }
                if (event.kind == key_kind::right) {
                    rename_.move_right((event.mods & mod_ctrl) != 0);
                    return true;
                }
                if (event.kind == key_kind::home) {
                    rename_.home();
                    return true;
                }
                if (event.kind == key_kind::end) {
                    rename_.end();
                    return true;
                }
                if (event.kind == key_kind::character) {
                    rename_.insert(encode_utf8(event.ch));
                    return true;
                }
                return true;
            }
            case overlay::context_menu: {
                if (event.kind == key_kind::mouse) {
                    auto const& mouse = event.mouse;
                    if (!mouse.press) {
                        return true;
                    }
                    if (mouse.button == 2) {
                        overlay_ = overlay::none;
                        return true;
                    }
                    if (mouse.button == 0) {
                        bool const inside = mouse.x >= context_x_ && mouse.x < context_x_ + context_w_ &&
                                            mouse.y >= context_y_ && mouse.y < context_y_ + context_h_;
                        if (inside) {
                            int const row = mouse.y - context_y_ - 1;
                            if (row >= 0 && std::cmp_less(row, context_items().size())) {
                                overlay_index_ = row;
                                activate_context_item();
                            }
                        } else {
                            overlay_ = overlay::none;
                        }
                    }
                    return true;
                }
                int const count = static_cast<int>(context_items().size());
                if (event.kind == key_kind::up) {
                    overlay_index_ = std::max(0, overlay_index_ - 1);
                    return true;
                }
                if (event.kind == key_kind::down) {
                    overlay_index_ = std::min(std::max(0, count - 1), overlay_index_ + 1);
                    return true;
                }
                if (event.kind == key_kind::enter) {
                    activate_context_item();
                    return true;
                }
                return true;
            }
            case overlay::history: {
                int const count = static_cast<int>(history_matches_.size());
                if (event.kind == key_kind::up) {
                    history_cursor_ = std::max(0, history_cursor_ - 1);
                    return true;
                }
                if (event.kind == key_kind::down) {
                    history_cursor_ = std::min(std::max(0, count - 1), history_cursor_ + 1);
                    return true;
                }
                if (event.kind == key_kind::enter) {
                    apply_history_match();
                    return true;
                }
                if (event.kind == key_kind::backspace) {
                    if (!history_query_.empty()) {
                        history_query_.pop_back();
                        history_cursor_ = 0;
                        refresh_history_matches();
                    }
                    return true;
                }
                // Ctrl+R again walks to the next match, like a shell.
                if (event.kind == key_kind::character && (event.mods & mod_ctrl) != 0 &&
                    (event.ch == U'r' || event.ch == U'R'))
                {
                    if (count > 0) {
                        history_cursor_ = (history_cursor_ + 1) % count;
                    }
                    return true;
                }
                if (event.kind == key_kind::character && event.mods == 0) {
                    history_query_  += encode_utf8(event.ch);
                    history_cursor_  = 0;
                    refresh_history_matches();
                    return true;
                }
                return true;
            }
            case overlay::none: return false;
        }
        return true;
    }

    bool app::handle_chat_key(key_event const& event) {
        bool const ctrl  = (event.mods & mod_ctrl) != 0;
        bool const alt   = (event.mods & mod_alt) != 0;
        bool const shift = (event.mods & mod_shift) != 0;

        // Plain Shift+Tab (the terminal sends `CSI Z`, decoded as `backtab`
        // with no modifier) cycles the active agent.
        if (!ctrl && event.kind == key_kind::backtab) {
            cycle_agent();
            return true;
        }

        if (ctrl) {
            switch (event.ch) {
                case U'p': open_palette(); return true;
                case U'n':
                case U't': new_session(); return true;
                case U'w': close_tab(active_tab_); return true;
                case U'o': open_sessions(); return true;
                case U'm': open_models(); return true;
                case U'r': open_history_search(); return true;
                case U'e': toggle_all_folds(); return true;
                case U'j':
                    // Ctrl+J is the portable newline fallback when the terminal
                    // cannot distinguish Shift+Enter from Enter.
                    composer_.newline();
                    refresh_completions();
                    return true;
                case U'l': clear_active_session(); return true;
                case U'c':
                    // Clear the composer first, then cancel a running turn,
                    // and only quit when there is nothing left to clear.
                    if (!composer_.empty()) {
                        composer_.clear();
                        dismiss_completions();
                        status_ = "input cleared";
                    } else if (busy_ && !session_id_.empty()) {
                        std::string error;
                        (void) client_->cancel(session_id_, error);
                        status_ = "cancelling…";
                    } else {
                        quit_ = true;
                    }
                    return true;
                case U'd': quit_ = true; return true;
                default: break;
            }
        }

        // Mouse wheel scrolls the transcript; a left-button drag selects text
        // and copies it on release. The agent/composer never needs the raw
        // mouse event, so consume it here.
        if (event.kind == key_kind::mouse) {
            auto const& mouse = event.mouse;
            mouse_x_          = mouse.x;
            mouse_y_          = mouse.y;
            if (tab_bar_y_ >= 0 && mouse.y == tab_bar_y_) {
                if (mouse.wheel) {
                    int const max_first = std::max(0, static_cast<int>(tabs_.size()) - 1);
                    tab_first_          = std::clamp(tab_first_ - mouse.wheel_dir, 0, max_first);
                    return true;
                }
                if (mouse.button == 0 && mouse.press && !mouse.motion) {
                    if (plus_begin_ >= 0 && mouse.x >= plus_begin_ && mouse.x < plus_end_) {
                        tab_hits_.clear();
                        new_session();
                        return true;
                    }
                    for (auto const& hit : tab_hits_) {
                        if (mouse.x >= hit.close_begin && mouse.x < hit.close_end) {
                            // Consume the strip geometry: a double-click arrives
                            // as several press events in one read, and the old
                            // hit boxes would close a different tab each time.
                            tab_hits_.clear();
                            close_tab(hit.index);
                            return true;
                        }
                        if (mouse.x >= hit.begin && mouse.x < hit.end) {
                            tab_hits_.clear();
                            activate_tab(hit.index);
                            return true;
                        }
                    }
                }
                return true;
            }
            if (mouse.wheel) {
                int const step = 3;
                scroll_        = std::clamp(scroll_ - mouse.wheel_dir * step, 0, max_scroll_);
                clear_selection();
                return true;
            }
            if (mouse.button == 2 && mouse.press) {
                open_context_menu(mouse.x, mouse.y);
                return true;
            }
            if (mouse.button == 0) {
                if (mouse.motion) {
                    update_selection(mouse.x, mouse.y);
                    if (mouse.x != selection_anchor_x_ || mouse.y != selection_anchor_y_) {
                        pending_fold_ = -1;
                    }
                } else if (mouse.press) {
                    pending_fold_ = -1;
                    // Only the transcript is selectable; a click elsewhere just
                    // drops any old highlight.
                    if (mouse.y >= last_body_top_ && mouse.y < last_body_top_ + last_body_height_) {
                        pending_fold_ = fold_target_at(mouse.y);
                        begin_selection(mouse.x, mouse.y);
                    } else {
                        clear_selection();
                    }
                } else {
                    update_selection(mouse.x, mouse.y);
                    // A click without a drag on a fold header toggles the entry;
                    // a real drag keeps its selection and copies as usual.
                    if (pending_fold_ >= 0 && selection_anchor_x_ == selection_focus_x_ &&
                        selection_anchor_y_ == selection_focus_y_)
                    {
                        toggle_entry(static_cast<std::size_t>(pending_fold_));
                        clear_selection();
                    } else {
                        finish_selection();
                    }
                    pending_fold_ = -1;
                }
            }
            return true;
        }

        // Any key dismisses a finished selection highlight.
        if (has_selection_) {
            clear_selection();
        }

        if (ctrl && event.kind == key_kind::home) {
            scroll_ = max_scroll_;
            return true;
        }
        if (ctrl && event.kind == key_kind::end) {
            scroll_ = 0;
            return true;
        }

        // While the completion popup is open it owns the navigation keys.
        if (!completions_.empty()) {
            int const count = static_cast<int>(completions_.size());
            if (event.kind == key_kind::up) {
                completion_index_ = std::max(0, completion_index_ - 1);
                return true;
            }
            if (event.kind == key_kind::down) {
                completion_index_ = std::min(count - 1, completion_index_ + 1);
                return true;
            }
            if (event.kind == key_kind::tab) {
                apply_completion();
                return true;
            }
            if (event.kind == key_kind::escape) {
                dismiss_completions();
                return true;
            }
            if (event.kind == key_kind::enter && !alt && !shift && !ctrl) {
                apply_completion();
                return true;
            }
        }

        int const composer_width = std::max(1, term_->width() - 3);

        switch (event.kind) {
            case key_kind::enter:
                if (alt || shift || ctrl) {
                    composer_.newline();
                    refresh_completions();
                } else {
                    submit();
                }
                return true;
            case key_kind::tab:
                // Tab with no open popup tries to start a completion.
                refresh_completions();
                return true;
            case key_kind::backspace:
                if (alt || ctrl) {
                    (void) composer_.backspace_word();
                } else {
                    (void) composer_.backspace();
                }
                refresh_completions();
                return true;
            case key_kind::del:
                (void) composer_.delete_forward();
                refresh_completions();
                return true;
            case key_kind::left:
                composer_.move_left(ctrl);
                refresh_completions();
                return true;
            case key_kind::right:
                composer_.move_right(ctrl);
                refresh_completions();
                return true;
            case key_kind::home:
                composer_.home();
                refresh_completions();
                return true;
            case key_kind::end:
                composer_.end();
                refresh_completions();
                return true;
            case key_kind::up:
                // On the first visual row Up recalls history; deeper in a
                // multi-line draft it moves the cursor.
                if (composer_.history_active() || composer_.cursor_row_col(composer_width).first == 0) {
                    (void) composer_.history_prev();
                    dismiss_completions();
                } else {
                    composer_.move_up(composer_width);
                    refresh_completions();
                }
                return true;
            case key_kind::down:
                if (composer_.history_active() ||
                    composer_.cursor_row_col(composer_width).first + 1 >= composer_.row_count(composer_width))
                {
                    (void) composer_.history_next();
                    dismiss_completions();
                } else {
                    composer_.move_down(composer_width);
                    refresh_completions();
                }
                return true;
            case key_kind::page_up: scroll_ = std::min(max_scroll_, scroll_ + kPageScrollRows); return true;
            case key_kind::page_down: scroll_ = std::max(0, scroll_ - kPageScrollRows); return true;
            case key_kind::paste:
                if (composer_.empty() && !event.paste.empty() && event.paste.front() == '!') {
                    composer_.insert(bang_to_cli(event.paste));
                } else {
                    composer_.insert(event.paste);
                }
                refresh_completions();
                return true;
            case key_kind::character:
                if (!ctrl) {
                    if (event.ch == U'!' && composer_.empty()) {
                        composer_.insert(".cli ");
                    } else {
                        composer_.insert(encode_utf8(event.ch));
                    }
                    refresh_completions();
                }
                return true;
            case key_kind::escape: {
                dismiss_completions();
                auto const now = std::chrono::steady_clock::now();
                if (escape_pending_ && now - last_escape_ <= kEscapeWindow) {
                    escape_pending_ = false;
                    if (busy_ && !session_id_.empty()) {
                        std::string error;
                        (void) client_->cancel(session_id_, error);
                        status_ = "interrupting…";
                    }
                } else {
                    escape_pending_ = true;
                    last_escape_    = now;
                }
                return true;
            }
            default: return true;
        }
    }

    void app::submit() {
        if (busy_) {
            return;
        }
        std::string text = bang_to_cli(composer_.text());
        if (trim_view(text).empty()) {
            return;
        }

        // A leading `/slug` runs a palette command instead of prompting the
        // agent. Autocomplete inserts exactly this form, so Tab+Enter works.
        if (text.front() == '/') {
            std::string const slug = command_slug(trim_view(text.substr(1)));
            for (auto const& item : commands_) {
                if (command_slug(item.label) == slug) {
                    record_history(text);
                    composer_.clear();
                    dismiss_completions();
                    scroll_ = 0;
                    execute_command(item.label);
                    return;
                }
            }
        }

        record_history(text);
        composer_.clear();
        dismiss_completions();
        scroll_ = 0;

        // A new prompt starts a new timeline segment: never merge its chunks
        // into an entry from an earlier turn.
        message_index_.clear();
        thought_index_.clear();

        // The "New session." placeholder belongs to an unused tab; the first
        // real submission replaces it with the conversation itself.
        std::erase_if(transcript_, [](entry const& item) {
            return item.kind == entry_kind::info && item.text == "New session.";
        });

        // Give an untitled session a deterministic title from its first real
        // submission, so the tab strip and list are useful immediately. A
        // `.note` wrapper is stripped from the displayed user message.
        std::string display_text = text;
        if (auto const note = note_content(text); note.has_value()) {
            display_text = *note;
        }
        if (session_title_.empty()) {
            session_title_ = text::title_from_input(display_text);
            if (!session_title_.empty() && active_tab_ >= 0 && std::cmp_less(active_tab_, tabs_.size())) {
                tabs_.at(static_cast<std::size_t>(active_tab_)).title = session_title_;
            }
        }

        add_entry(entry_kind::user, display_text);

        if (session_id_.empty()) {
            add_entry(entry_kind::error, "No active session.");
            return;
        }

        std::string error;
        if (needs_resume_) {
            if (!client_->resume_session(session_id_, options_.cwd, error, agent_)) {
                add_entry(entry_kind::error, error);
                return;
            }
            needs_resume_ = false;
            if (active_tab_ >= 0 && std::cmp_less(active_tab_, tabs_.size())) {
                tabs_.at(static_cast<std::size_t>(active_tab_)).live = true;
            }
        }
        if (!client_->send_prompt(session_id_, text, error)) {
            add_entry(entry_kind::error, error);
            return;
        }
        busy_   = true;
        status_ = "thinking…";
    }

    void app::record_history(std::string const& text) {
        if (text.empty()) {
            return;
        }
        // Monotonic within a millisecond so two submissions in the same tick
        // still keep a deterministic newest-first order.
        std::int64_t now = history_now_ms();
        for (auto const& item : history_entries_) {
            now = std::max(now, item.last_used + 1);
        }
        record_history_use(history_entries_, text, now);
        prune_history(history_entries_, static_cast<std::size_t>(kHistoryLimit), now);
        persist_history();
        sync_composer_history();
    }

    void app::load_history() {
        history_entries_.clear();
        if (options_.cwd.empty()) {
            sync_composer_history();
            return;
        }

        std::string error;
        auto const  raw = state::kv_get(history_storage_key(options_.cwd), error);
        if (raw) {
            if (auto parsed = deserialize_history(*raw)) {
                history_entries_ = std::move(*parsed);
                auto const now   = history_now_ms();
                prune_history(history_entries_, static_cast<std::size_t>(kHistoryLimit), now);
                sync_composer_history();
                return;
            }
        }

        // First run for this directory (or a corrupt payload): seed usage from
        // the stored user messages, which carry their own timestamps.
        state::session_filter filter;
        filter.directory = options_.cwd;
        filter.kind      = "tui";
        filter.limit     = static_cast<std::size_t>(kHistorySessionLimit);
        auto sessions    = state::list_sessions(filter, error);

        for (auto const& session : std::views::reverse(sessions)) {
            for (auto const& message : state::session_messages(session.id, error)) {
                if (message.role != "user") {
                    continue;
                }
                auto const        data = nlohmann::json::parse(message.data, nullptr, false);
                std::string const text = data.is_object() ? data.value("text", std::string{}) : std::string{};
                if (!text.empty()) {
                    seed_history_use(history_entries_, text, message.time_created * 1000);
                }
            }
        }
        auto const now = history_now_ms();
        prune_history(history_entries_, static_cast<std::size_t>(kHistoryLimit), now);
        persist_history();
        sync_composer_history();
    }

    void app::persist_history() {
        if (options_.cwd.empty()) {
            return;
        }
        std::string error;
        (void) state::kv_set(history_storage_key(options_.cwd), serialize_history(history_entries_), error);
    }

    void app::sync_composer_history() {
        auto const               now    = history_now_ms();
        auto const               ranked = rank_history(history_entries_, now);
        std::vector<std::string> ordered;
        ordered.reserve(ranked.size());
        // The composer walks history from back() as the most preferred entry.
        for (auto const& it : std::views::reverse(ranked)) {
            ordered.push_back(it.text);
        }
        composer_.history_set(std::move(ordered));
    }

    void app::open_history_search() {
        dismiss_completions();
        overlay_ = overlay::history;
        history_query_.clear();
        history_cursor_ = 0;
        refresh_history_matches();
    }

    void app::refresh_history_matches() {
        history_matches_ = search_history(history_entries_, history_query_, history_now_ms());
        history_cursor_  = std::clamp(history_cursor_, 0, std::max(0, static_cast<int>(history_matches_.size()) - 1));
    }

    void app::apply_history_match() {
        if (history_matches_.empty()) {
            overlay_ = overlay::none;
            return;
        }
        std::size_t const entry_index = history_matches_.at(static_cast<std::size_t>(history_cursor_));
        std::string const text        = history_entries_.at(entry_index).text;
        auto const&       entries     = composer_.history();
        auto const        found       = std::ranges::find(entries, text);
        if (found != entries.end()) {
            composer_.history_jump(static_cast<std::size_t>(std::distance(entries.begin(), found)));
        } else {
            composer_.set_text(text);
        }
        dismiss_completions();
        overlay_ = overlay::none;
    }

    void app::on_update(acp::update const& update) {
        if (update.kind == "agent_changed") {
            apply_agent_from_engine(update.agent);
            return;
        }
        if (update.kind == "chain_script") {
            script_ = update.text;
            return;
        }
        if (update.kind == "chain_context") {
            // The built script panel already shows what was added, and a note's
            // delta duplicates the message the user just typed. Don't echo it.
            return;
        }
        if (update.kind == "chain_output") {
            // `.cli`, `.list` and friends produce real output, not just context.
            // A folded-only update (empty text) still applies to an entry that
            // was already streamed.
            if (!update.message_id.empty()) {
                if (auto* existing = find_entry(update.message_id); existing != nullptr) {
                    existing->text   += update.text;
                    existing->folded  = existing->folded || update.folded;
                    return;
                }
            }
            if (!update.text.empty()) {
                add_entry(entry_kind::output, update.text, {}, {}, update.message_id, update.plain, update.folded);
            }
            return;
        }
        if (update.kind == "session_usage") {
            input_tokens_   = update.input_tokens;
            output_tokens_  = update.output_tokens;
            total_tokens_   = update.total_tokens;
            context_tokens_ = update.context_tokens;
            context_limit_  = update.context_limit;
            if (!update.model.empty()) {
                model_ = update.model;
            }
            if (active_tab_ >= 0 && std::cmp_less(active_tab_, tabs_.size())) {
                tab& value           = tabs_.at(static_cast<std::size_t>(active_tab_));
                value.input_tokens   = input_tokens_;
                value.output_tokens  = output_tokens_;
                value.total_tokens   = total_tokens_;
                value.context_tokens = context_tokens_;
                value.context_limit  = context_limit_;
                if (!update.model.empty()) {
                    value.model = update.model;
                }
            }
            return;
        }
        if (update.kind == "message_meta") {
            if (auto* target = find_entry(update.message_id); target != nullptr) {
                if (!update.agent.empty()) {
                    target->agent = update.agent;
                }
                if (!update.model.empty()) {
                    target->model = update.model;
                }
                if (update.duration_ms >= 0) {
                    target->duration_ms = update.duration_ms;
                }
                if (!update.usage.empty()) {
                    target->usage = update.usage;
                }
            }
            return;
        }
        if (update.kind == "agent_message_chunk") {
            if (update.text.empty()) {
                return;
            }
            if (!update.message_id.empty()) {
                auto const iter = message_index_.find(update.message_id);
                if (iter != message_index_.end() && iter->second < transcript_.size()) {
                    auto& target  = transcript_.at(iter->second);
                    target.text  += update.text;
                    if (!update.agent.empty()) {
                        target.agent = update.agent;
                    }
                    if (!update.model.empty()) {
                        target.model = update.model;
                    }
                    if (update.duration_ms >= 0) {
                        target.duration_ms = update.duration_ms;
                    }
                    if (!update.usage.empty()) {
                        target.usage = update.usage;
                    }
                    return;
                }
                std::size_t const index = transcript_.size();
                add_entry(entry_kind::assistant, update.text, {}, {}, update.message_id);
                auto& target = transcript_.back();
                if (!update.agent.empty()) {
                    target.agent = update.agent;
                }
                if (!update.model.empty()) {
                    target.model = update.model;
                }
                if (update.duration_ms >= 0) {
                    target.duration_ms = update.duration_ms;
                }
                if (!update.usage.empty()) {
                    target.usage = update.usage;
                }
                message_index_[update.message_id] = index;
                return;
            }
            if (!transcript_.empty() && transcript_.back().kind == entry_kind::assistant) {
                transcript_.back().text += update.text;
            } else {
                add_entry(entry_kind::assistant, update.text);
            }
            return;
        }

        if (update.kind == "agent_thought_chunk") {
            if (update.text.empty()) {
                return;
            }
            if (!update.message_id.empty()) {
                auto const iter = thought_index_.find(update.message_id);
                if (iter != thought_index_.end() && iter->second < transcript_.size()) {
                    transcript_.at(iter->second).text += update.text;
                    return;
                }
                std::size_t const index = transcript_.size();
                add_entry(entry_kind::thought, update.text, {}, {}, update.message_id);
                thought_index_[update.message_id] = index;
                return;
            }
            if (!transcript_.empty() && transcript_.back().kind == entry_kind::thought) {
                transcript_.back().text += update.text;
            } else {
                add_entry(entry_kind::thought, update.text);
            }
            return;
        }

        if (update.kind == "tool_call") {
            entry* target = find_entry(update.tool_call_id);
            if (target == nullptr) {
                add_entry(entry_kind::tool, {}, update.title, update.status, update.tool_call_id);
            } else {
                target->title  = update.title;
                target->status = update.status;
            }
            return;
        }

        if (update.kind == "tool_call_update") {
            entry* target = find_entry(update.tool_call_id);
            if (target == nullptr) {
                add_entry(entry_kind::tool, {}, update.title, update.status, update.tool_call_id);
                target = &transcript_.back();
            }
            if (!update.status.empty()) {
                target->status = update.status;
            }
            if (!update.text.empty()) {
                target->detail = update.text;
            }
            if (update.folded) {
                target->folded = true;
            }
            if (!update.agent.empty()) {
                target->agent = update.agent;
            }
            if (!update.model.empty()) {
                target->model = update.model;
            }
            if (update.duration_ms >= 0) {
                target->duration_ms = update.duration_ms;
            }
            if (!update.usage.empty()) {
                target->usage = update.usage;
            }
            return;
        }
    }

    void app::on_permission(acp::permission_request const& request) {
        dismiss_completions();
        permission_     = request;
        has_permission_ = true;
        overlay_        = overlay::permission;
        overlay_index_  = 0;
    }

    void app::on_question(acp::question_request const& request) {
        dismiss_completions();
        question_        = request;
        has_question_    = true;
        overlay_         = overlay::question;
        question_index_  = 0;
        question_cursor_ = 0;
        question_typing_ = false;
        question_input_.clear();
        question_selected_.assign(request.items.size(), {});
        question_custom_.assign(request.items.size(), {});
    }

    void app::answer_question_option(int option_index) {
        if (!has_question_ || question_index_ < 0 || std::cmp_greater_equal(question_index_, question_.items.size())) {
            return;
        }
        auto const& item   = question_.items.at(static_cast<std::size_t>(question_index_));
        auto&       chosen = question_selected_.at(static_cast<std::size_t>(question_index_));
        auto const  count  = static_cast<int>(item.options.size());

        if (option_index >= 0 && option_index < count) {
            std::string const label = item.options.at(static_cast<std::size_t>(option_index)).label;
            if (item.multiple) {
                auto const found = std::ranges::find(chosen, label);
                if (found == chosen.end()) {
                    chosen.push_back(label);
                } else {
                    chosen.erase(found);
                }
                return;
            }
            chosen.assign(1, label);
            advance_question();
            return;
        }
        if (item.multiple && option_index == count) {
            advance_question();
            return;
        }
        // The custom row: switch to free-form input.
        question_typing_ = true;
        question_input_.clear();
    }

    void app::advance_question() {
        question_typing_ = false;
        question_input_.clear();
        ++question_index_;
        question_cursor_ = 0;
        if (std::cmp_greater_equal(question_index_, question_.items.size())) {
            submit_question();
        }
    }

    void app::submit_question() {
        if (!has_question_) {
            return;
        }
        nlohmann::json answers = nlohmann::json::array();
        for (std::size_t index = 0; index < question_.items.size(); ++index) {
            answers.push_back({
              {"selected", question_selected_.at(index)},
              {  "custom",   question_custom_.at(index)},
            });
        }
        client_->respond_question(question_.id, answers);
        has_question_ = false;
        overlay_      = overlay::none;
    }

    void app::on_prompt_done(bool success, std::string const& reason, std::string const& error) {
        busy_ = false;
        save_active_tab();
        persist_workspace();
        if (!success) {
            add_entry(entry_kind::error, error.empty() ? "the turn failed" : error);
            status_ = "failed";
            return;
        }
        if (reason == "cancelled") {
            status_ = "cancelled";
        } else if (reason == "max_turn_requests") {
            status_ = "turn limit reached";
        } else {
            status_.clear();
        }
    }

    void app::on_log(std::string_view text) {
        log_.append(text);
        if (log_.size() > kLogLimit) {
            log_.erase(0, log_.size() - kLogLimit);
        }
    }

    void app::on_resize() {
        // The next render reads the new size from the terminal.
    }

    void app::on_agent_exit() {
        busy_ = false;
        add_entry(entry_kind::error, "The agent process exited. Restart with Ctrl+M or quit.");
        status_ = "agent exited";
    }

    void app::open_palette() {
        dismiss_completions();
        overlay_ = overlay::palette;
        palette_query_.clear();
        palette_index_ = 0;
    }

    void app::open_help() {
        dismiss_completions();
        overlay_       = overlay::help;
        overlay_index_ = 0;
    }

    void app::open_sessions() {
        dismiss_completions();
        refresh_sessions();
        overlay_       = overlay::sessions;
        overlay_index_ = 0;
        if (!sessions_.empty()) {
            preview_session(sessions_.front().id);
        }
    }

    void app::open_models() {
        dismiss_completions();
        refresh_models();
        overlay_       = overlay::models;
        overlay_index_ = 0;
    }

    void app::open_themes() {
        dismiss_completions();
        theme_before_overlay_ = theme_name_;
        auto const& themes    = all_themes();
        overlay_index_        = 0;
        for (std::size_t index = 0; index < themes.size(); ++index) {
            if (themes.at(index).name == theme_name_) {
                overlay_index_ = static_cast<int>(index);
                break;
            }
        }
        overlay_ = overlay::themes;
    }

    void app::apply_theme(std::string_view name, bool persist) {
        if (!has_theme(name)) {
            return;
        }
        theme_      = make_theme(name);
        theme_name_ = std::string(name);
        if (persist) {
            std::string error;
            (void) state::kv_set(kThemeStorageKey, theme_name_, error);
        }
    }

    void app::refresh_sessions() {
        sessions_.clear();
        state::session_filter filter;
        filter.kind = "tui";
        if (!options_.cwd.empty()) {
            filter.directory = options_.cwd;
        }
        std::string error;
        for (auto const& summary : state::list_sessions(filter, error)) {
            session_entry record;
            record.id       = summary.id;
            record.cwd      = summary.directory;
            record.model    = summary.model;
            record.provider = summary.provider;
            record.title    = summary.title;
            record.updated  = static_cast<double>(summary.time_updated);
            sessions_.push_back(std::move(record));
        }
    }

    void app::preview_session(std::string const& identifier) {
        if (identifier == preview_id_ && preview_active_) {
            return;
        }
        preview_transcript_.clear();
        preview_id_     = identifier;
        preview_active_ = true;
        preview_title_.clear();
        preview_provider_.clear();

        std::string error;
        auto        session = state::load_session(identifier, error);
        if (!session) {
            entry item;
            item.kind = entry_kind::error;
            item.text = "Could not load session " + identifier;
            preview_transcript_.push_back(std::move(item));
            return;
        }
        preview_title_    = session->title;
        preview_provider_ = session->provider;
        load_session_entries(preview_transcript_, identifier, session->provider.empty());
        if (preview_transcript_.empty()) {
            entry item;
            item.kind = entry_kind::info;
            item.text = "Empty session.";
            preview_transcript_.push_back(std::move(item));
        }
    }

    void app::clear_preview() {
        preview_active_ = false;
        preview_id_.clear();
        preview_title_.clear();
        preview_provider_.clear();
        preview_transcript_.clear();
    }

    void app::open_rename() {
        if (session_id_.empty()) [[unlikely]] {
            status_ = "no session to rename";
            return;
        }
        dismiss_completions();
        rename_.set_text(session_title_);
        overlay_ = overlay::rename;
    }

    void app::commit_rename() {
        std::string const title = std::string(trim_view(rename_.text()));
        overlay_                = overlay::none;
        if (title.empty() || session_id_.empty() || title == session_title_) {
            return;
        }
        session_title_ = title;
        if (active_tab_ >= 0 && std::cmp_less(active_tab_, tabs_.size())) {
            tabs_.at(static_cast<std::size_t>(active_tab_)).title = title;
        }
        for (auto& item : sessions_) {
            if (item.id == session_id_) {
                item.title = title;
            }
        }

        std::string error;
        bool        stored = false;
        if (client_->alive() && !needs_resume_) {
            stored = client_->rename_session(session_id_, title, error);
        }
        if (!stored && !state::set_session_title(session_id_, title, error)) {
            add_entry(entry_kind::error, error);
            return;
        }
        status_ = "renamed";
    }

    std::string app::tab_title(tab const& value) {
        if (!value.title.empty()) {
            return value.title;
        }
        for (auto const& item : value.transcript) {
            if (item.kind != entry_kind::user) {
                continue;
            }
            std::string text = std::string(trim_view(item.text));
            if (text.empty()) {
                continue;
            }
            auto const newline = text.find('\n');
            if (newline != std::string::npos) {
                text.resize(newline);
            }
            if (text.size() > kTabTitleMax) {
                text.resize(kTabTitleMax);
                text += "…";
            }
            return text;
        }
        return "New session";
    }

    void app::load_session_entries(std::vector<entry>& out, std::string_view identifier, bool chain_mode) {
        std::string error;
        // Prefer the agent's durable display timeline: it keeps tool calls,
        // edits, thoughts and output in the exact order they happened. Older
        // sessions have no timeline, so fall back to the projected messages.
        if (auto stored = state::load_session(identifier, error)) {
            auto const metadata = nlohmann::json::parse(stored->metadata, nullptr, false);
            if (metadata.is_object()) {
                auto const timeline = metadata.find("timeline");
                if (timeline != metadata.end() && timeline->is_array() && !timeline->empty()) {
                    bool last_user_cli = false;
                    for (auto const& item : *timeline) {
                        if (!item.is_object()) {
                            continue;
                        }
                        std::string const kind = item.value("kind", std::string{});
                        std::string       text = item.value("text", std::string{});
                        entry             value;
                        value.agent = item.value("agent", std::string{});
                        value.model = item.value("model", std::string{});
                        if (auto const duration = item.find("durationMs");
                            duration != item.end() && duration->is_number_integer())
                        {
                            value.duration_ms = duration->get<std::int64_t>();
                        }
                        if (auto const usage = item.find("usage"); usage != item.end() && usage->is_object()) {
                            value.usage = usage_from_json(*usage);
                        }
                        if (kind == "user") {
                            if (auto const note = note_content(text); note.has_value()) {
                                text = *note;
                            }
                            if (text.empty()) {
                                continue;
                            }
                            std::string_view const command = trim_view(text);
                            last_user_cli                  = command == ".cli" || command.starts_with(".cli ") ||
                                                             command.starts_with(".cli\t") || command.starts_with('!');
                            value.kind                     = entry_kind::user;
                            value.text                     = std::move(text);
                        } else if (kind == "assistant") {
                            last_user_cli = false;
                            if (text.empty()) {
                                continue;
                            }
                            value.kind = entry_kind::assistant;
                            value.text = std::move(text);
                        } else if (kind == "thought") {
                            last_user_cli = false;
                            if (text.empty()) {
                                continue;
                            }
                            value.kind = entry_kind::thought;
                            value.text = std::move(text);
                        } else if (kind == "tool") {
                            last_user_cli = false;
                            value.kind    = entry_kind::tool;
                            value.title   = item.value("title", std::string{});
                            value.status  = item.value("status", std::string{});
                            value.detail  = item.value("detail", std::string{});
                            value.id      = item.value("id", std::string{});
                            value.folded  = item.value("folded", false);
                        } else if (kind == "output") {
                            if (text.empty()) {
                                continue;
                            }
                            value.kind    = entry_kind::output;
                            value.text    = std::move(text);
                            value.plain   = item.value("plain", false) || last_user_cli;
                            value.folded  = item.value("folded", false);
                            last_user_cli = false;
                        } else if (kind == "error") {
                            last_user_cli = false;
                            if (text.empty()) {
                                continue;
                            }
                            value.kind = entry_kind::error;
                            value.text = std::move(text);
                        } else {
                            last_user_cli = false;
                            if (text.empty()) {
                                continue;
                            }
                            value.kind = entry_kind::info;
                            value.text = std::move(text);
                        }
                        out.push_back(std::move(value));
                    }
                    return;
                }
            }
        }

        auto const messages = state::session_messages(identifier, error);

        std::string last_user;
        std::string chain_context;
        bool        last_user_cli = false;
        for (auto const& message : messages) {
            auto const  data = nlohmann::json::parse(message.data, nullptr, false);
            std::string text = data.is_object() ? data.value("text", std::string{}) : std::string{};
            if (message.role == "user") {
                if (auto const note = note_content(text); note.has_value()) {
                    text = *note;
                }
                last_user                  = text;
                std::string_view const cmd = trim_view(last_user);
                last_user_cli =
                  cmd == ".cli" || cmd.starts_with(".cli ") || cmd.starts_with(".cli\t") || cmd.starts_with('!');
                if (!text.empty()) {
                    entry item;
                    item.kind = entry_kind::user;
                    item.text = std::move(text);
                    out.push_back(std::move(item));
                }
                continue;
            }
            if (message.role != "assistant") {
                if (!text.empty()) {
                    entry item;
                    item.kind = entry_kind::info;
                    item.text = std::move(text);
                    out.push_back(std::move(item));
                }
                continue;
            }

            std::string kind    = data.is_object() ? data.value("kind", std::string{}) : std::string{};
            auto const  context = data.is_object() ? data.value("context", text) : text;
            if (kind.empty() && chain_mode) {
                // Older records only stored the cumulative chain context. Infer
                // what the turn was from the command and show just its delta.
                std::string const invocation = std::string(trim_view(last_user));
                std::string       token;
                if (!invocation.empty() && (invocation.front() == '.' || invocation.front() == '-')) {
                    auto const end = invocation.find_first_of(" \t");
                    token          = invocation.substr(0, end);
                    token.erase(0, 1);
                }
                if (token.empty() || token == "note") {
                    kind = "context";
                } else if (token == "reply" || token.starts_with("ai.") || token.starts_with("chat.")) {
                    kind = "assistant";
                } else {
                    kind = "output";
                }
                if (context.starts_with(chain_context)) {
                    text = context.substr(chain_context.size());
                    while (!text.empty() && (text.front() == '\n' || text.front() == '\r')) {
                        text.erase(0, 1);
                    }
                }
            } else if (kind.empty()) {
                kind = "assistant";
            }
            chain_context = context;

            if (kind == "context" || text.empty()) {
                continue;
            }
            entry item;
            item.kind     = kind == "output" ? entry_kind::output : entry_kind::assistant;
            item.text     = std::move(text);
            item.plain    = kind == "output" && last_user_cli;
            last_user_cli = false;
            out.push_back(std::move(item));
        }
    }

    void app::restore_tab_usage(
      tab&             value,
      std::string_view metadata,
      std::int64_t     tokens_input,
      std::int64_t     tokens_output) {
        value.input_tokens  = tokens_input;
        value.output_tokens = tokens_output;
        value.total_tokens  = tokens_input + tokens_output;
        auto const data     = nlohmann::json::parse(metadata, nullptr, false);
        if (data.is_object()) {
            if (auto const total = data.find("tokens_total"); total != data.end() && total->is_number()) {
                value.total_tokens = total->get<std::int64_t>();
            }
            if (auto const context = data.find("context_tokens"); context != data.end() && context->is_number()) {
                value.context_tokens = context->get<std::int64_t>();
            }
            if (auto const limit = data.find("context_limit"); limit != data.end() && limit->is_number()) {
                value.context_limit = limit->get<std::int64_t>();
            }
        }
    }

    bool app::conversation_empty() const {
        if (preview_active_) {
            return false;
        }
        return std::ranges::all_of(transcript_, [](entry const& item) {
            return item.kind == entry_kind::info;
        });
    }

    void app::save_active_tab() {
        if (active_tab_ < 0 || std::cmp_greater_equal(active_tab_, tabs_.size())) {
            return;
        }
        tab& value           = tabs_.at(static_cast<std::size_t>(active_tab_));
        value.session_id     = session_id_;
        value.title          = session_title_;
        value.agent          = agent_;
        value.model          = model_;
        value.transcript     = transcript_;
        value.scroll         = scroll_;
        value.input_tokens   = input_tokens_;
        value.output_tokens  = output_tokens_;
        value.total_tokens   = total_tokens_;
        value.context_tokens = context_tokens_;
        value.context_limit  = context_limit_;
    }

    void app::activate_tab(int const index) {
        if (busy_ || index < 0 || std::cmp_greater_equal(index, tabs_.size()) || index == active_tab_) [[unlikely]] {
            return;
        }
        save_active_tab();
        active_tab_    = index;
        session_id_    = tabs_.at(static_cast<std::size_t>(index)).session_id;
        session_title_ = tabs_.at(static_cast<std::size_t>(index)).title;
        agent_         = tabs_.at(static_cast<std::size_t>(index)).agent;
        model_         = tabs_.at(static_cast<std::size_t>(index)).model;
        update_agent_index();
        transcript_     = tabs_.at(static_cast<std::size_t>(index)).transcript;
        scroll_         = tabs_.at(static_cast<std::size_t>(index)).scroll;
        input_tokens_   = tabs_.at(static_cast<std::size_t>(index)).input_tokens;
        output_tokens_  = tabs_.at(static_cast<std::size_t>(index)).output_tokens;
        total_tokens_   = tabs_.at(static_cast<std::size_t>(index)).total_tokens;
        context_tokens_ = tabs_.at(static_cast<std::size_t>(index)).context_tokens;
        context_limit_  = tabs_.at(static_cast<std::size_t>(index)).context_limit;
        message_index_.clear();
        thought_index_.clear();
        needs_resume_ = !tabs_.at(static_cast<std::size_t>(index)).live;
        persist_workspace();
    }

    void app::open_tab(std::string_view identifier) {
        save_active_tab();

        tab value;
        value.session_id = identifier;
        value.agent      = agent_;
        std::string error;
        bool        chain_mode = true;
        if (auto stored = state::load_session(identifier, error)) {
            value.title = stored->title;
            chain_mode  = stored->provider.empty();
            if (!stored->agent.empty()) {
                value.agent = stored->agent;
            }
            value.model = stored->model;
            restore_tab_usage(value, stored->metadata, stored->tokens_input, stored->tokens_output);
        }
        load_session_entries(value.transcript, identifier, chain_mode);

        tabs_.push_back(std::move(value));
        active_tab_    = static_cast<int>(tabs_.size()) - 1;
        session_id_    = identifier;
        session_title_ = tabs_.back().title;
        agent_         = tabs_.back().agent;
        model_         = tabs_.back().model;
        update_agent_index();
        transcript_     = tabs_.back().transcript;
        scroll_         = 0;
        input_tokens_   = tabs_.back().input_tokens;
        output_tokens_  = tabs_.back().output_tokens;
        total_tokens_   = tabs_.back().total_tokens;
        context_tokens_ = tabs_.back().context_tokens;
        context_limit_  = tabs_.back().context_limit;
        message_index_.clear();
        thought_index_.clear();
        needs_resume_ = true;
        persist_workspace();
    }

    void app::close_tab(int index) {
        if (busy_ || index < 0 || std::cmp_greater_equal(index, tabs_.size())) {
            return;
        }
        if (tabs_.size() == 1) {
            // Closing the last tab resets the conversation instead of quitting:
            // the TUI stays open with a clean session. Do not close the session
            // first: `session/reset` needs it to still exist so the stored
            // history/timeline is dropped instead of resurrected on restart.
            clear_active_session();
            composer_.clear();
            dismiss_completions();
            return;
        }
        if ((index == active_tab_) && (!session_id_.empty())) {
            std::string error;
            (void) client_->close_session(session_id_, error);
        }
        tabs_.erase(tabs_.begin() + index);
        if (active_tab_ > index) {
            --active_tab_;
        } else if (active_tab_ == index) {
            active_tab_ = std::min(index, static_cast<int>(tabs_.size()) - 1);
            session_id_ = tabs_.at(static_cast<std::size_t>(active_tab_)).session_id;
            agent_      = tabs_.at(static_cast<std::size_t>(active_tab_)).agent;
            model_      = tabs_.at(static_cast<std::size_t>(active_tab_)).model;
            update_agent_index();
            transcript_     = tabs_.at(static_cast<std::size_t>(active_tab_)).transcript;
            scroll_         = tabs_.at(static_cast<std::size_t>(active_tab_)).scroll;
            input_tokens_   = tabs_.at(static_cast<std::size_t>(active_tab_)).input_tokens;
            output_tokens_  = tabs_.at(static_cast<std::size_t>(active_tab_)).output_tokens;
            total_tokens_   = tabs_.at(static_cast<std::size_t>(active_tab_)).total_tokens;
            context_tokens_ = tabs_.at(static_cast<std::size_t>(active_tab_)).context_tokens;
            context_limit_  = tabs_.at(static_cast<std::size_t>(active_tab_)).context_limit;
            message_index_.clear();
            thought_index_.clear();
            needs_resume_ = !tabs_.at(static_cast<std::size_t>(active_tab_)).live;
        }
        persist_workspace();
    }

    void app::next_tab() {
        if (tabs_.size() < 2) {
            return;
        }
        activate_tab((active_tab_ + 1) % static_cast<int>(tabs_.size()));
    }

    void app::previous_tab() {
        if (tabs_.size() < 2) {
            return;
        }
        activate_tab((active_tab_ - 1 + static_cast<int>(tabs_.size())) % static_cast<int>(tabs_.size()));
    }

    void app::persist_workspace() {
        if (options_.cwd.empty()) {
            return;
        }
        save_active_tab();
        state::workspace_record record;
        record.directory = options_.cwd;
        for (auto const& value : tabs_) {
            if (value.session_id.empty()) {
                continue;
            }
            // Empty sessions are never stored, so don't remember them either:
            // restoring an id with no row would make the next prompt resume a
            // session the agent cannot load.
            std::string error;
            if (state::load_session(value.session_id, error)) {
                record.open.push_back(value.session_id);
            }
        }
        record.active = session_id_;
        std::string error;
        (void) state::set_workspace(record, error);
    }

    void app::restore_workspace() {
        std::string error;
        auto        record = state::workspace(options_.cwd, error);
        if (!record || record->open.empty()) {
            return;
        }
        for (auto const& identifier : record->open) {
            if (identifier.empty()) {
                continue;
            }
            tab value;
            value.session_id = identifier;
            bool chain_mode  = true;
            auto stored      = state::load_session(identifier, error);
            if (!stored) {
                // The workspace can outlive a session that was never prompted
                // (empty sessions are not stored), so drop stale ids.
                continue;
            }
            value.title = stored->title;
            chain_mode  = stored->provider.empty();
            if (!stored->agent.empty()) {
                value.agent = stored->agent;
            }
            value.model = stored->model;
            restore_tab_usage(value, stored->metadata, stored->tokens_input, stored->tokens_output);
            load_session_entries(value.transcript, identifier, chain_mode);
            tabs_.push_back(std::move(value));
        }
        if (tabs_.empty()) {
            return;
        }
        int active = 0;
        for (std::size_t i = 0; i < tabs_.size(); ++i) {
            if (tabs_.at(i).session_id == record->active) {
                active = static_cast<int>(i);
            }
        }
        active_tab_    = active;
        session_id_    = tabs_.at(static_cast<std::size_t>(active)).session_id;
        session_title_ = tabs_.at(static_cast<std::size_t>(active)).title;
        agent_         = tabs_.at(static_cast<std::size_t>(active)).agent;
        model_         = tabs_.at(static_cast<std::size_t>(active)).model;
        update_agent_index();
        transcript_     = tabs_.at(static_cast<std::size_t>(active)).transcript;
        scroll_         = tabs_.at(static_cast<std::size_t>(active)).scroll;
        input_tokens_   = tabs_.at(static_cast<std::size_t>(active)).input_tokens;
        output_tokens_  = tabs_.at(static_cast<std::size_t>(active)).output_tokens;
        total_tokens_   = tabs_.at(static_cast<std::size_t>(active)).total_tokens;
        context_tokens_ = tabs_.at(static_cast<std::size_t>(active)).context_tokens;
        context_limit_  = tabs_.at(static_cast<std::size_t>(active)).context_limit;
        needs_resume_   = true;
    }

    void app::refresh_agents() {
        auto const& advertised = client_->agents();
        if (!advertised.empty()) {
            agents_ = advertised;
        }
        update_agent_index();
        assign_agent_colors();
    }

    void app::assign_agent_colors() {
        agent_colors_.clear();
        std::vector<color> used;
        used.reserve(kAgentPalette.size() + agents_.size());
        for (auto const& item : kAgentPalette) {
            used.push_back(color::rgb(item.red, item.green, item.blue));
        }

        // Hand-picked colors first, so a custom agent cannot claim one before
        // the built-in it belongs to is seen.
        for (auto const& agent : agents_) {
            for (auto const& item : kAgentPalette) {
                if (item.name == agent.name) {
                    agent_colors_.emplace(agent.name, color::rgb(item.red, item.green, item.blue));
                    break;
                }
            }
        }
        for (auto const& agent : agents_) {
            if (agent_colors_.contains(agent.name)) {
                continue;
            }
            color const assigned = unique_agent_color(agent.name, used);
            used.push_back(assigned);
            agent_colors_.emplace(agent.name, assigned);
        }
    }

    void app::update_agent_index() {
        for (std::size_t index = 0; index < agents_.size(); ++index) {
            if (agents_.at(index).name == agent_) {
                agent_index_ = static_cast<int>(index);
                return;
            }
        }
        agent_index_ = 0;
        if (!agents_.empty()) {
            agent_ = agents_.front().name;
        }
    }

    acp::agent_entry const* app::current_agent() const {
        if (agents_.empty()) {
            return nullptr;
        }
        int const index = std::clamp(agent_index_, 0, static_cast<int>(agents_.size()) - 1);
        return &agents_.at(static_cast<std::size_t>(index));
    }

    color app::agent_color() const {
        std::string_view const name =
          current_agent() != nullptr ? std::string_view(current_agent()->name) : std::string_view(agent_);
        if (auto const found = agent_colors_.find(std::string(name)); found != agent_colors_.end()) {
            return found->second;
        }
        return agent_color_for(name);
    }

    std::string app::agent_label() const {
        if (auto const* selected = current_agent(); selected != nullptr) {
            return capitalize_first(selected->title.empty() ? selected->name : selected->title);
        }
        return capitalize_first(agent_);
    }

    void app::select_agent(std::string const& name) {
        if (name.empty()) {
            return;
        }
        agent_ = name;
        update_agent_index();
        if (active_tab_ >= 0 && std::cmp_less(active_tab_, tabs_.size())) {
            tabs_.at(static_cast<std::size_t>(active_tab_)).agent = agent_;
        }
        // Only a session the engine currently holds can be changed; a tab that
        // still needs a resume will pass the agent on `session/resume`.
        if (!session_id_.empty() && !needs_resume_ && client_->alive()) {
            std::string error;
            if (!client_->set_agent(session_id_, agent_, error)) {
                add_entry(entry_kind::error, error);
                return;
            }
        }
        // The badge in the status bar already names the agent; a transient
        // "agent: …" message would only duplicate it.
        status_.clear();
    }

    void app::apply_agent_from_engine(std::string const& name) {
        if (name.empty()) {
            return;
        }
        agent_ = name;
        for (std::size_t index = 0; index < agents_.size(); ++index) {
            if (agents_.at(index).name == name) {
                agent_index_ = static_cast<int>(index);
                break;
            }
        }
        if (active_tab_ >= 0 && std::cmp_less(active_tab_, tabs_.size())) {
            tabs_.at(static_cast<std::size_t>(active_tab_)).agent = agent_;
        }
        status_.clear();
    }

    void app::cycle_agent() {
        if (agents_.empty()) {
            return;
        }
        int const next =
          (std::clamp(agent_index_, 0, static_cast<int>(agents_.size()) - 1) + 1) % static_cast<int>(agents_.size());
        select_agent(agents_.at(static_cast<std::size_t>(next)).name);
    }

    void app::refresh_git() {
        git_ = {};
        if (options_.cwd.empty()) {
            return;
        }
        try {
            if (!git::is_inside_worktree(options_.cwd)) {
                return;
            }
            git_.repo   = true;
            git_.branch = git::current_branch(options_.cwd);
            if (git_.branch.empty()) {
                git_.branch = "detached";
            }

            int               added     = 0;
            int               modified  = 0;
            int               deleted   = 0;
            int               untracked = 0;
            std::string const status    = git::status_short(options_.cwd);
            std::size_t       start     = 0;
            while (start < status.size()) {
                auto const        end = status.find('\n', start);
                std::string const line =
                  status.substr(start, end == std::string::npos ? std::string::npos : end - start);
                start = end == std::string::npos ? status.size() : end + 1;
                if (line.size() < 2) {
                    continue;
                }
                char const pos_x = line.at(0);
                char const pos_y = line.at(1);
                if (pos_x == '?' && pos_y == '?') {
                    ++untracked;
                } else if (pos_x == 'A' || pos_y == 'A') {
                    ++added;
                } else if (pos_x == 'D' || pos_y == 'D') {
                    ++deleted;
                } else {
                    ++modified;
                }
            }

            auto const add = [&](int count, char sign) {
                if (count <= 0) {
                    return;
                }
                if (!git_.changes.empty()) {
                    git_.changes.push_back(' ');
                }
                git_.changes.push_back(sign);
                git_.changes += std::to_string(count);
            };
            add(added, '+');
            add(modified, '~');
            add(deleted, '-');
            add(untracked, '?');
            if (git_.changes.empty()) {
                git_.changes = "clean";
            }

            std::string const log     = git::log_oneline(1, options_.cwd);
            auto const        eol     = log.find('\n');
            std::string       subject = log.substr(0, eol);
            // Drop the short hash so only the commit title remains.
            auto const space          = subject.find(' ');
            if (space != std::string::npos) {
                subject.erase(0, space + 1);
            }
            git_.subject = std::move(subject);
        } catch (...) {
            // A broken repository (or a libgit2 error) must never take down the
            // render loop; just show no git badge.
            git_ = {};
        }
    }

    void app::refresh_models() {
        models_.clear();
        if (provider_.empty()) {
            return;
        }
        std::string const binary = acp::find_prompt_binary();
        std::string const cmd    = shell_quote(binary) + " ai." + provider_ + " --list 2>/dev/null";
        // NOLINTNEXTLINE(bugprone-command-processor, cert-env33-c)
        FILE* pipe               = ::popen(cmd.c_str(), "r");
        if (pipe == nullptr) {
            return;
        }
        std::array<char, kModelBufferSize> line{};
        while (std::fgets(line.data(), static_cast<int>(line.size()), pipe) != nullptr) {
            auto const value = trim_view(line.data());
            if (value.empty()) {
                continue;
            }
            auto const space = value.find_first_of(" \t");
            models_.emplace_back(value.substr(0, space));
        }
        (void) ::pclose(pipe);
    }

    void app::new_session() {
        if (busy_) {
            return;
        }
        dismiss_completions();
        std::string error;
        std::string resolved_model;
        auto const  identifier = client_->new_session(options_.cwd, error, agent_, &resolved_model);
        if (!identifier) {
            add_entry(entry_kind::error, error);
            return;
        }
        save_active_tab();
        if (provider_.empty()) {
            model_.clear();
        } else if (!resolved_model.empty()) {
            model_ = resolved_model;
        }
        tab value;
        value.session_id = *identifier;
        value.agent      = agent_;
        value.model      = model_;
        value.live       = true;
        tabs_.push_back(std::move(value));
        active_tab_ = static_cast<int>(tabs_.size()) - 1;
        session_id_ = *identifier;
        session_title_.clear();
        needs_resume_   = false;
        input_tokens_   = 0;
        output_tokens_  = 0;
        total_tokens_   = 0;
        context_tokens_ = 0;
        context_limit_  = 0;
        clear_transcript();
        scroll_ = 0;
        add_entry(entry_kind::info, "New session.");
        persist_workspace();
    }

    void app::load_session(std::string const& identifier) {
        if (busy_) {
            return;
        }
        dismiss_completions();
        for (std::size_t i = 0; i < tabs_.size(); ++i) {
            if (tabs_.at(i).session_id == identifier) {
                activate_tab(static_cast<int>(i));
                return;
            }
        }
        open_tab(identifier);
    }

    void app::restart_agent(std::string const& model) {
        if (busy_) {
            return;
        }
        dismiss_completions();
        client_->stop();
        std::string error;
        auto const argv = agent_argv(acp::find_prompt_binary(), provider_, model, options_.provider_args, options_.yes);
        if (!client_->spawn(argv, options_.cwd, error) || !client_->initialize(error)) {
            add_entry(entry_kind::error, error);
            return;
        }
        refresh_agents();
        std::string resolved_model;
        auto const  identifier = client_->new_session(options_.cwd, error, agent_, &resolved_model);
        if (!identifier) {
            add_entry(entry_kind::error, error);
            return;
        }
        session_id_ = *identifier;
        model_      = resolved_model.empty() ? model : resolved_model;
        tabs_.clear();
        tab value;
        value.session_id = *identifier;
        value.agent      = agent_;
        value.model      = model_;
        value.live       = true;
        tabs_.push_back(std::move(value));
        active_tab_     = 0;
        needs_resume_   = false;
        input_tokens_   = 0;
        output_tokens_  = 0;
        total_tokens_   = 0;
        context_tokens_ = 0;
        context_limit_  = 0;
        clear_transcript();
        scroll_ = 0;
        add_entry(entry_kind::info, "Model set to " + model + ".");
        persist_workspace();
    }

    void app::execute_command(std::string const& label) {
        for (auto const& item : commands_) {
            if (item.label == label) {
                if (item.action) {
                    item.action();
                }
                return;
            }
        }
    }

    std::vector<app::command> app::filtered_commands() const {
        std::vector<std::pair<int, command const*>> ranked;
        for (auto const& item : commands_) {
            auto const result = fuzzy_match(item.label, palette_query_);
            if (result.matched) {
                ranked.emplace_back(result.score, &item);
            }
        }
        std::ranges::sort(ranked, [](auto const& lhs, auto const& rhs) {
            return lhs.first > rhs.first;
        });
        std::vector<command> out;
        out.reserve(ranked.size());
        for (auto const& [score, item] : ranked) {
            (void) score;
            out.push_back(*item);
        }
        return out;
    }

    std::vector<styled_line> app::header_lines(int width) {
        std::vector<styled_line> out;
        tab_hits_.clear();
        tab_bar_y_  = -1;
        plus_begin_ = -1;
        plus_end_   = -1;
        if (tabs_.empty()) {
            tab_first_ = 0;
            return out;
        }

        struct tab_item {
            int         index = 0;
            std::string label;
            int         width = 0;
        };

        std::vector<tab_item> items;
        items.reserve(tabs_.size());
        int const label_cap = std::clamp(width / 4, 6, 24);
        for (std::size_t i = 0; i < tabs_.size(); ++i) {
            tab const&  value = tabs_.at(i);
            std::string label = tab_title(value);
            if (std::cmp_equal(i, active_tab_)) {
                // The active tab's snapshot may lag behind the live view.
                tab live        = value;
                live.transcript = transcript_;
                label           = tab_title(live);
            }
            label                = clip_to_width(label, label_cap);
            // " label  " or " label ×": leading space, label, a space, and the
            // close slot (hidden until the tab is hovered).
            int const item_width = visible_width(label) + 3;
            items.push_back({.index = static_cast<int>(i), .label = std::move(label), .width = item_width});
        }

        int const last_index = static_cast<int>(items.size()) - 1;
        int const active     = std::clamp(active_tab_, 0, last_index);
        tab_first_           = std::clamp(tab_first_, 0, last_index);

        // Reserve room for the overflow arrows and the trailing `+` button.
        int const  plus_width = 2;
        auto const fits       = [&](int first, int last) {
            int used = (first > 0 ? 2 : 0) + (last < last_index ? 2 : 0) + plus_width;
            for (int i = first; i <= last; ++i) {
                used += items.at(static_cast<std::size_t>(i)).width;
            }
            return used <= width;
        };

        int first = std::min(tab_first_, active);
        int last  = first;
        while (last < last_index && fits(first, last + 1)) {
            ++last;
        }
        while (active > last) {
            ++first;
            last = first;
            while (last < last_index && fits(first, last + 1)) {
                ++last;
            }
        }
        // A very narrow terminal still gets one tab: shrink its label.
        if (!fits(first, first)) {
            int const arrows = (first > 0 ? 2 : 0) + (first < last_index ? 2 : 0);
            int const room   = std::max(4, width - arrows - plus_width);
            auto&     item   = items.at(static_cast<std::size_t>(first));
            item.label       = clip_to_width(item.label, std::max(1, room - 3));
            item.width       = visible_width(item.label) + 3;
        }
        tab_first_ = first;

        int const   bar_row = static_cast<int>(out.size());
        style const dim     = theme_.dim().with_bg(theme_.panel);
        styled_line bar;
        int         pos_x = 0;
        if (first > 0) {
            bar.append("‹ ", dim);
            pos_x += 2;
        }
        for (int i = first; i <= last; ++i) {
            auto const& item          = items.at(static_cast<std::size_t>(i));
            bool const  is_active     = i == active_tab_;
            int const   begin         = pos_x;
            int const   close_begin   = begin + 1 + visible_width(item.label) + 1;
            int const   close_end     = close_begin + 1;
            int const   end           = close_end;
            bool const  hovered       = mouse_y_ == bar_row && mouse_x_ >= begin && mouse_x_ < end;
            bool const  close_hovered = hovered && mouse_x_ >= close_begin && mouse_x_ < close_end;
            color const tab_bg        = is_active ? theme_.surface : theme_.panel;
            style       text_style    = is_active ? theme_.accent_style().with_bg(tab_bg) : dim;
            if (!is_active && hovered) {
                text_style = theme_.base().with_fg(theme_.fg).with_bg(tab_bg);
            }
            bar.append(" " + item.label + " ", text_style);
            style close_style = text_style;
            if (hovered) {
                close_style = theme_.base().with_fg(theme_.error).with_bg(tab_bg);
                if (close_hovered) {
                    close_style = close_style.with_attrs(attr_bold);
                }
            }
            bar.append(hovered ? "×" : " ", close_style);
            pos_x = end;
            tab_hits_.push_back({
              .index       = item.index,
              .begin       = begin,
              .end         = end,
              .close_begin = close_begin,
              .close_end   = close_end,
            });
        }
        if (last < last_index) {
            bar.append(" ›", dim);
            pos_x += 2;
        }
        plus_begin_             = pos_x;
        bool const plus_hovered = mouse_y_ == bar_row && mouse_x_ >= pos_x && mouse_x_ < pos_x + plus_width;
        bar.append(" ", dim);
        bar.append("+",
                   plus_hovered ? theme_.accent_style().with_bg(theme_.surface).with_attrs(attr_bold)
                                : theme_.accent_style().with_bg(theme_.panel));
        pos_x     += plus_width;
        plus_end_  = pos_x;
        out.push_back(std::move(bar));
        tab_bar_y_ = bar_row;
        return out;
    }

    std::vector<styled_line> app::status_lines() const {
        style const dim     = theme_.dim().with_bg(theme_.panel);
        style const surface = theme_.panel_style();
        style const bar     = theme_.accent_style().with_fg(agent_color()).with_bg(theme_.panel);
        int const   inset   = 2;
        int const   width   = term_->width();
        int const   inner   = std::max(1, width - 1 - inset);

        std::string right;
        if (!busy_ && !status_.empty()) {
            right = status_ + "  ";
        }

        // The working animation lives on the left, ahead of the agent badge, so
        // it reads as activity instead of a right-aligned status.
        styled_line line;
        if (busy_) {
            std::string_view const frame =
              kSpinnerFrames.at(static_cast<std::size_t>(spinner_) % kSpinnerFrames.size());
            line.append(frame, style{.fg = theme_.accent, .bg = theme_.panel, .attrs = attr_bold});
            line.append(" working", style{.fg = theme_.accent, .bg = theme_.panel});
            line.append(" · ", dim);
        }
        // The agent badge keeps its own color in the status bar too, so the
        // active controller is visible even in chain mode (no model line).
        if (!agent_.empty()) {
            line.append(agent_label(), style{.fg = agent_color(), .bg = theme_.panel, .attrs = attr_bold});
            line.append(" · ", dim);
        }
        std::string provider_model;
        if (!provider_.empty()) {
            provider_model = provider_;
        }
        if (!model_.empty()) {
            if (!provider_model.empty()) {
                provider_model += '/';
            }
            provider_model += model_;
        }
        if (!provider_model.empty()) {
            line.append(provider_model, dim);
            line.append(" · ", dim);
        }
        line.append(fs::short_path(options_.cwd, kStatusPathWidth), dim);
        if (git_.repo) {
            line.append(":", dim);
            line.append(git_.branch, style{.fg = theme_.accent, .bg = theme_.panel});
            if (!git_.changes.empty() && git_.changes != "clean") {
                line.append(git_.changes, style{.fg = theme_.warning, .bg = theme_.panel});
            }
        }
        auto const total_tokens = total_tokens_ > 0 ? total_tokens_ : input_tokens_ + output_tokens_;
        bool const has_percent  = context_limit_ > 0 && context_tokens_ > 0;
        if (total_tokens > 0 || has_percent) {
            line.append(" · ", dim);
            if (total_tokens > 0) {
                line.append(format_tokens(total_tokens) + " tok", dim);
            }
            if (has_percent) {
                if (total_tokens > 0) {
                    line.append(" · ", dim);
                }
                auto const percent = std::clamp(
                  std::llround(static_cast<double>(context_tokens_) * 100.0 / static_cast<double>(context_limit_)),
                  0LL,
                  100LL);
                line.append(std::to_string(percent) + "% ctx", dim);
            }
        }

        int const available = std::max(0, inner - static_cast<int>(right.size()));
        if (line.width() > available) {
            // Clip span-by-span so the agent badge keeps its color even when
            // the working directory and git details overflow the row.
            line = clip_styled_line(line, available);
        }

        int const padding = std::max(0, inner - line.width() - static_cast<int>(right.size()));
        line.append(std::string(static_cast<std::size_t>(padding), ' '), dim);
        line.append(right, dim);

        // The status bar is a chat block like the composer: an accent bar, a
        // 2-cell inset, and one blank padding line above and below the text.
        std::vector<styled_line> out;
        push_block_line(out, styled_line{}, width, surface, bar, inset);
        push_block_line(out, line, width, surface, bar, inset);
        push_block_line(out, styled_line{}, width, surface, bar, inset);
        return out;
    }

    std::vector<styled_line> app::hint_lines(int width) const {
        if (!conversation_empty()) {
            return {};
        }
        constexpr std::string_view kHint  = "Ctrl+P";
        int const                  hint_w = visible_width(kHint);
        int const                  pad    = std::max(0, (width - hint_w) / 2);
        styled_line                line;
        line.append(std::string(static_cast<std::size_t>(pad), ' '), theme_.base());
        line.append(kHint, theme_.dim());
        return {std::move(line)};
    }

    std::vector<styled_line> app::composer_lines(int width) const {
        style const surface = theme_.surface_style();
        style const bar     = theme_.accent_style().with_fg(agent_color()).with_bg(theme_.surface);
        int const   inset   = 2;
        int const   inner   = std::max(1, width - 1 - inset);

        std::vector<styled_line> content;
        if (composer_.empty()) {
            content.push_back(make_line(provider_.empty() ? "Write a prompt (.note, .ai.*, .reply)…" : "Ask anything…",
                                        theme_.dim().with_bg(theme_.surface)));
        } else {
            for (auto const& raw : split_newlines(composer_.text())) {
                content.push_back(style_script_line(raw, theme_.base().with_bg(theme_.surface)));
            }
        }
        content = wrap_lines(content, inner);

        // The composer is a chat block like the ones above: an accent bar, a
        // 2-cell inset, and one blank line of padding above and below the text.
        std::vector<styled_line> out;
        push_block_line(out, styled_line{}, width, surface, bar, inset);
        for (auto const& line : content) {
            push_block_line(out, line, width, surface, bar, inset);
        }
        push_block_line(out, styled_line{}, width, surface, bar, inset);
        return out;
    }

    std::vector<styled_line> app::script_lines(int width) const {
        std::vector<styled_line> out;
        if (script_.empty()) {
            return out;
        }
        auto lines = split_script_lines(script_);
        while (!lines.empty() && lines.back().empty()) {
            lines.pop_back();
        }
        style const              panel_base = theme_.base().with_bg(theme_.panel);
        markdown_theme const     markdown   = make_markdown_theme(theme_, panel_base);
        std::vector<styled_line> rendered;
        for (auto const& raw : lines) {
            if (auto const note = note_content(raw); note.has_value()) {
                // A note is one script line, even when its text spans multiple
                // lines. Collapse its whitespace and keep a single clipped row so
                // the panel previews the script instead of trailing off into the
                // tail of a long note.
                std::string preview;
                bool        pending_space = false;
                for (char const character : *note) {
                    if (std::isspace(static_cast<std::uint8_t>(character)) != 0) {
                        pending_space = true;
                        continue;
                    }
                    if (pending_space && !preview.empty()) {
                        preview += ' ';
                    }
                    pending_space  = false;
                    preview       += character;
                }
                auto note_lines = render_inline(preview, std::max(1, width - 1), markdown, panel_base);
                if (!note_lines.empty()) {
                    styled_line line = std::move(note_lines.front());
                    if (note_lines.size() > 1) {
                        line.append("…", panel_base);
                    }
                    rendered.push_back(std::move(line));
                }
            } else {
                rendered.push_back(style_script_line(raw, theme_.dim().with_bg(theme_.panel)));
            }
        }
        std::size_t const max_lines = 3;
        std::size_t const start     = rendered.size() > max_lines ? rendered.size() - max_lines : 0;
        for (std::size_t index = start; index < rendered.size(); ++index) {
            out.push_back(std::move(rendered.at(index)));
        }
        return out;
    }

    std::vector<styled_line> app::transcript_lines(int width, std::vector<line_hit>* hits) const {
        std::vector<styled_line> out;
        int const                block_width = std::max(1, width);
        int const                inset       = 2;
        style const              surface     = theme_.surface_style();
        style const              bar         = theme_.accent_style().with_bg(theme_.surface);
        if (hits != nullptr) {
            hits->clear();
        }

        // A preview is styled with the previewed session's mode, not the live
        // one: chain sessions render their scripts verbatim, chat sessions their
        // prose as Markdown.
        bool const chain_mode = preview_active_ ? preview_provider_.empty() : provider_.empty();
        if (preview_active_) {
            styled_line header;
            header.append("Preview  ", theme_.dim());
            header.append(preview_title_.empty() ? preview_id_ : preview_title_,
                          theme_.accent_style().with_attrs(attr_bold));
            out.push_back(std::move(header));
            out.emplace_back();
            if (hits != nullptr) {
                hits->emplace_back();
                hits->emplace_back();
            }
        }

        entry_kind  previous_kind = entry_kind::info;
        bool        first_entry   = true;
        auto const& items         = preview_active_ ? preview_transcript_ : transcript_;
        for (std::size_t entry_index = 0; entry_index < items.size(); ++entry_index) {
            auto const& item        = items.at(entry_index);
            // A blank line starts each new turn (a user message) and separates a
            // reply from the message it answers, so agent output never looks like
            // part of the user's own block.
            bool const starts_turn  = item.kind == entry_kind::user;
            bool const answers_user = (item.kind == entry_kind::assistant || item.kind == entry_kind::output) &&
                                      previous_kind == entry_kind::user;
            if (!first_entry && (starts_turn || answers_user)) {
                out.emplace_back();
                if (hits != nullptr) {
                    hits->emplace_back();
                }
            }
            previous_kind                       = item.kind;
            first_entry                         = false;
            std::string const text              = rstrip_newlines(item.text);
            std::size_t const begin             = out.size();
            bool              foldable          = false;
            std::size_t       fold_header_lines = 0;
            switch (item.kind) {
                case entry_kind::user: {
                    style const user_style = theme_.base().with_fg(theme_.user).with_bg(theme_.surface);
                    std::string user_text  = rstrip_newlines(item.text);
                    if (auto const note = note_content(user_text); note.has_value()) {
                        user_text = *note;
                    }
                    // A chain command is a script and must stay verbatim; a bare
                    // message is prose, so format its inline Markdown.
                    std::string_view const trimmed   = trim_view(user_text);
                    bool const             is_script = chain_mode && !trimmed.empty() && trimmed.front() == '.';
                    if (is_script) {
                        std::vector<styled_line> content;
                        for (auto const& raw : split_newlines(user_text)) {
                            content.push_back(style_script_line(raw, user_style));
                        }
                        push_block(out, std::move(content), block_width, surface, bar, inset);
                    } else {
                        int const            inner    = std::max(1, block_width - inset - 1);
                        markdown_theme const markdown = make_markdown_theme(theme_, user_style);
                        auto                 lines    = render_markdown(user_text, inner, markdown);
                        push_block(out, std::move(lines), block_width, surface, bar, inset, /*wrap_content=*/false);
                    }
                    break;
                }
                case entry_kind::assistant: {
                    int const            inner    = std::max(1, block_width - inset - 1);
                    markdown_theme const markdown = make_markdown_theme(theme_, theme_.base());
                    auto                 lines    = render_markdown(text, inner, markdown);
                    // Only user input is boxed; a reply is plain indented text.
                    push_inset(out, std::move(lines), block_width, theme_.base(), inset, /*wrap_content=*/false);
                    if (auto const footer = response_footer(item.agent, item.model, item.duration_ms, item.usage);
                        !footer.empty())
                    {
                        out.emplace_back();
                        push_inset(out, {make_line(footer, theme_.dim())}, block_width, theme_.base(), inset);
                    }
                    break;
                }
                case entry_kind::output: {
                    // Margin lives outside the panel: keep two cells of page
                    // background on each side so the box does not span the whole
                    // width, and keep the original inset as inner padding.
                    int const margin                = block_width >= 8 ? 2 : 0;
                    int const box_width             = std::max(1, block_width - margin * 2);
                    int const inner                 = std::max(1, box_width - 1 - inset);
                    // Command output sits in its own padded panel so the
                    // background frames the text instead of hugging it. Rebase
                    // the palette onto the panel background so every span
                    // (tables, rules, footers, code) paints the same surface.
                    theme output_theme              = theme_;
                    output_theme.bg                 = theme_.surface;
                    output_theme.code_bg            = theme_.surface;
                    style const          output_bg  = output_theme.base();
                    style const          output_bar = output_theme.base().with_fg(theme_.muted);
                    markdown_theme const markdown   = make_markdown_theme(output_theme, output_bg);
                    auto                 rendered =
                      render_output(text, inner, markdown, output_theme, item.expanded, item.plain, item.folded);
                    foldable          = rendered.foldable;
                    // +1 for the panel's blank top padding row, so the click
                    // target still lands on the first real header line.
                    fold_header_lines = static_cast<std::size_t>(rendered.header_lines) + 1;
                    std::vector<styled_line> block;
                    push_block(
                      block,
                      std::move(rendered.lines),
                      box_width,
                      output_bg,
                      output_bar,
                      inset,
                      /*wrap_content=*/false,
                      "┃");
                    for (auto const& line : block) {
                        styled_line row;
                        row.append(std::string(static_cast<std::size_t>(margin), ' '), theme_.base());
                        for (auto const& span : line.spans) {
                            row.append(span.text, span.st);
                        }
                        row.append(std::string(static_cast<std::size_t>(margin), ' '), theme_.base());
                        out.push_back(std::move(row));
                    }
                    if (auto const footer = response_footer(item.agent, item.model, item.duration_ms, item.usage);
                        !footer.empty())
                    {
                        out.emplace_back();
                        push_inset(out, {make_line(footer, theme_.dim())}, block_width, theme_.base(), inset);
                    }
                    break;
                }
                case entry_kind::thought: {
                    style const thought_style = theme_.base().with_fg(theme_.thinking).with_attrs(attr_italic);
                    auto const  lines         = split_newlines(text);
                    styled_line header;
                    header.append(item.expanded ? "▾ " : "▸ ",
                                  theme_.base().with_fg(theme_.thinking).with_attrs(attr_bold));
                    header.append("thinking", theme_.base().with_fg(theme_.thinking).with_attrs(attr_bold));
                    if (!item.expanded) {
                        header.append(" · " + std::to_string(lines.size()) + (lines.size() == 1 ? " line" : " lines"),
                                      theme_.dim().with_attrs(attr_italic));
                    }
                    push_inset(out, {std::move(header)}, block_width, theme_.base(), inset);
                    if (item.expanded) {
                        std::vector<styled_line> content;
                        content.reserve(lines.size());
                        for (auto const& raw : lines) {
                            content.push_back(make_line(raw, thought_style));
                        }
                        push_inset(out, std::move(content), block_width, theme_.base(), inset + 2);
                    }
                    foldable          = true;
                    fold_header_lines = 1;
                    break;
                }
                case entry_kind::tool: {
                    style const tool_style = theme_.base().with_fg(theme_.tool);
                    styled_line line;
                    if (!item.detail.empty()) {
                        line.append(item.expanded ? "▾ " : "▸ ", tool_style);
                    }
                    line.append("⚙ ", tool_style);
                    line.append(item.title.empty() ? std::string("tool") : item.title,
                                tool_style.with_attrs(attr_bold));
                    if (!item.status.empty()) {
                        line.append("  [" + item.status + "]", theme_.dim());
                    }
                    push_inset(out, {std::move(line)}, block_width, theme_.base(), inset);
                    if (!item.detail.empty()) {
                        // Show what the call actually did (an edit's diff, a
                        // command's output) without requiring a click: a short
                        // preview inline, the whole thing when expanded.
                        auto const        lines = split_newlines(item.detail);
                        std::size_t const limit = item.expanded ? lines.size() : std::min<std::size_t>(lines.size(), 6);
                        std::vector<styled_line> detail;
                        detail.reserve(limit + 1);
                        for (std::size_t index = 0; index < limit; ++index) {
                            detail.push_back(make_line(lines.at(index), theme_.dim()));
                        }
                        if (limit < lines.size()) {
                            detail.push_back(
                              make_line("… " + std::to_string(lines.size() - limit) + " more line(s) · click to expand",
                                        theme_.dim()));
                        }
                        push_inset(out, std::move(detail), block_width, theme_.base(), inset + 2);
                        foldable          = true;
                        fold_header_lines = 1;
                    }
                    if (auto const footer = response_footer(item.agent, item.model, item.duration_ms, item.usage);
                        !footer.empty())
                    {
                        out.emplace_back();
                        push_inset(out, {make_line(footer, theme_.dim())}, block_width, theme_.base(), inset);
                    }
                    break;
                }
                case entry_kind::error: {
                    std::vector<styled_line> content;
                    for (auto const& raw : split_newlines(text)) {
                        content.push_back(make_line("✗ " + raw, theme_.base().with_fg(theme_.error)));
                    }
                    push_inset(out, std::move(content), block_width, theme_.base(), inset);
                    break;
                }
                case entry_kind::info: {
                    std::vector<styled_line> content;
                    for (auto const& raw : split_newlines(text)) {
                        content.push_back(make_line(raw, theme_.dim()));
                    }
                    push_inset(out, std::move(content), block_width, theme_.base(), inset);
                    break;
                }
            }
            if (hits != nullptr) {
                bool const        can_fold   = foldable && !preview_active_;
                std::size_t const header_end = begin + fold_header_lines;
                hits->reserve(hits->size() + (out.size() - begin));
                for (std::size_t line = begin; line < out.size(); ++line) {
                    hits->push_back(
                      line_hit{.entry = static_cast<int>(entry_index), .fold_header = can_fold && line < header_end});
                }
            }
        }
        return out;
    }

    void app::clear_selection() {
        selecting_          = false;
        has_selection_      = false;
        selection_anchor_x_ = 0;
        selection_anchor_y_ = 0;
        selection_focus_x_  = 0;
        selection_focus_y_  = 0;
    }

    void app::begin_selection(int pos_x, int pos_y) {
        selecting_          = true;
        has_selection_      = true;
        selection_anchor_x_ = pos_x;
        selection_anchor_y_ = pos_y;
        selection_focus_x_  = pos_x;
        selection_focus_y_  = pos_y;
    }

    void app::update_selection(int pos_x, int pos_y) {
        if (!selecting_) {
            return;
        }
        selection_focus_x_ = pos_x;
        selection_focus_y_ = pos_y;
        has_selection_     = true;
    }

    void app::finish_selection() {
        if (!selecting_) {
            return;
        }
        selecting_ = false;
        // A click without a drag is not a selection.
        if (selection_anchor_x_ == selection_focus_x_ && selection_anchor_y_ == selection_focus_y_) {
            clear_selection();
            return;
        }
        copy_selection();
    }

    void app::copy_selection() {
        auto const text = selected_text();
        if (text.empty()) {
            clear_selection();
            return;
        }
        copy_text(text);
    }

    void app::copy_text(std::string const& text) {
        if (text.empty()) {
            return;
        }
        // OSC 52: ask the terminal to put the text on the system clipboard. It
        // works over SSH and needs no external helper, which keeps the TUI free
        // of engine/clipboard dependencies.
        term_->write("\x1b]52;c;" + base64_encode(text) + "\x07");
        status_ = "copied " + std::to_string(text.size()) + " bytes";
    }

    void app::copy_all() {
        copy_text(transcript_text());
    }

    std::string app::transcript_text() const {
        std::string out;
        for (std::size_t index = 0; index < last_transcript_.size(); ++index) {
            std::string text;
            for (auto const& span : last_transcript_.at(index).spans) {
                text += span.text;
            }
            std::string piece = slice_columns(text, 3, term_->width());
            while (!piece.empty() && (piece.back() == ' ' || piece.back() == '\t')) {
                piece.pop_back();
            }
            out += piece;
            if (index + 1 != last_transcript_.size()) {
                out += '\n';
            }
        }
        while (!out.empty() && out.back() == '\n') {
            out.pop_back();
        }
        return out;
    }

    std::string app::selected_text() const {
        if (!has_selection_ || last_body_height_ <= 0) {
            return {};
        }

        int x_begin = selection_anchor_x_;
        int y_begin = selection_anchor_y_;
        int x_end   = selection_focus_x_;
        int y_end   = selection_focus_y_;
        if (y_begin > y_end || (y_begin == y_end && x_begin > x_end)) {
            std::swap(x_begin, x_end);
            std::swap(y_begin, y_end);
        }

        int const body_begin = last_body_top_;
        int const body_end   = last_body_top_ + last_body_height_ - 1;
        y_begin              = std::clamp(y_begin, body_begin, body_end);
        y_end                = std::clamp(y_end, body_begin, body_end);

        auto const& lines = last_transcript_;
        std::string out;
        for (int pos_y = y_begin; pos_y <= y_end; ++pos_y) {
            int const index = last_transcript_start_ + (pos_y - last_body_top_);
            if (index < 0 || std::cmp_greater_equal(index, lines.size())) {
                continue;
            }
            std::string text;
            for (auto const& span : lines.at(static_cast<std::size_t>(index)).spans) {
                text += span.text;
            }

            // Every transcript row starts with a three-cell gutter (the accent
            // bar plus its inset, or plain spaces), so a selection that starts
            // at the left edge copies the content without the decoration.
            int const   start_column = std::max(pos_y == y_begin ? x_begin : 0, 3);
            int const   end_column   = pos_y == y_end ? x_end + 1 : std::max(start_column, term_->width());
            std::string piece        = slice_columns(text, start_column, end_column);
            while (!piece.empty() && (piece.back() == ' ' || piece.back() == '\t')) {
                piece.pop_back();
            }
            out += piece;
            if (pos_y != y_end) {
                out += '\n';
            }
        }
        return out;
    }

    void app::paint_selection(screen& target) const {
        if (!has_selection_ || last_body_height_ <= 0) {
            return;
        }

        int x_begin = selection_anchor_x_;
        int y_begin = selection_anchor_y_;
        int x_end   = selection_focus_x_;
        int y_end   = selection_focus_y_;
        if (y_begin > y_end || (y_begin == y_end && x_begin > x_end)) {
            std::swap(x_begin, x_end);
            std::swap(y_begin, y_end);
        }

        int const body_begin = last_body_top_;
        int const body_end   = last_body_top_ + last_body_height_ - 1;
        y_begin              = std::clamp(y_begin, body_begin, body_end);
        y_end                = std::clamp(y_end, body_begin, body_end);

        for (int pos_y = y_begin; pos_y <= y_end; ++pos_y) {
            int const begin = pos_y == y_begin ? x_begin : 0;
            int const end   = pos_y == y_end ? x_end : target.width() - 1;
            for (int pos_x = std::max(0, begin); pos_x <= end && pos_x < target.width(); ++pos_x) {
                target.at(pos_x, pos_y).st.attrs |= attr_reverse;
            }
        }
    }

    std::vector<std::pair<std::string, bool>> app::context_items() const {
        return {
          { "Copy selection",            has_selection_},
          {       "Copy all", !last_transcript_.empty()},
          {"Clear selection",            has_selection_},
          {"Expand/Collapse",        context_fold_ >= 0},
        };
    }

    void app::open_context_menu(int pos_x, int pos_y) {
        // A right-click ends any in-progress drag but keeps its highlight.
        selecting_       = false;
        overlay_         = overlay::context_menu;
        context_x_       = pos_x;
        context_y_       = pos_y;
        context_fold_    = fold_target_at(pos_y);
        auto const items = context_items();
        overlay_index_   = 0;
        while (
          std::cmp_less(overlay_index_, items.size()) && !items.at(static_cast<std::size_t>(overlay_index_)).second)
        {
            ++overlay_index_;
        }
        if (std::cmp_greater_equal(overlay_index_, items.size())) {
            overlay_index_ = 0;
        }
    }

    void app::activate_context_item() {
        auto const items = context_items();
        if (overlay_index_ < 0 || std::cmp_greater_equal(overlay_index_, items.size())) {
            return;
        }
        if (!items.at(static_cast<std::size_t>(overlay_index_)).second) {
            return;
        }
        switch (overlay_index_) {
            case 0: copy_selection(); break;
            case 1: copy_all(); break;
            case 2: clear_selection(); break;
            case 3:
                if (context_fold_ >= 0) {
                    toggle_entry(static_cast<std::size_t>(context_fold_));
                }
                break;
            default: break;
        }
        overlay_ = overlay::none;
    }

    void app::build_context(screen& target, int width, int height) {
        auto const items      = context_items();
        int const  box_width  = std::min(24, std::max(1, width));
        int const  box_height = static_cast<int>(items.size()) + 2;

        int const pos_x = std::clamp(context_x_, 0, std::max(0, width - box_width));
        int       pos_y = context_y_;
        if (pos_y + box_height > height) {
            pos_y = context_y_ - box_height;
        }
        pos_y = std::clamp(pos_y, 0, std::max(0, height - box_height));

        // Remember the painted rectangle so a click can be mapped to its rows.
        context_x_ = pos_x;
        context_y_ = pos_y;
        context_w_ = box_width;
        context_h_ = box_height;

        int const                content_w = std::max(1, box_width - 2);
        std::vector<styled_line> lines;
        for (std::size_t index = 0; index < items.size(); ++index) {
            style text_style = theme_.panel_style();
            if (!items.at(index).second) {
                text_style = theme_.dim().with_bg(theme_.panel);
            } else if (std::cmp_equal(index, overlay_index_)) {
                text_style = theme_.base().with_bg(theme_.selection);
            }

            std::string label = " " + items.at(index).first;
            int const   used  = visible_width(label);
            if (used < content_w) {
                label.append(static_cast<std::size_t>(content_w - used), ' ');
            }
            styled_line line;
            line.append(label, text_style);
            lines.push_back(std::move(line));
        }

        element content = text(std::move(lines), 0, 1);
        element panel   = box(direction::vertical, {std::move(content)}, 0, 1);
        panel.border    = true;
        panel.title     = "Selection";
        panel.st        = theme_.panel_style();
        layout(panel, rect{.x = pos_x, .y = pos_y, .w = box_width, .h = box_height});
        paint(panel, target);
    }

    void app::build_history(screen& target, int width, int height) {
        int const panel_w   = std::min(70, std::max(1, width - 4));
        int const content_w = std::max(1, panel_w - 4);

        styled_line query;
        query.append("> ", theme_.accent_style().with_bg(theme_.panel));
        query.append(history_query_.empty() ? "search history" : history_query_,
                     history_query_.empty() ? theme_.dim().with_bg(theme_.panel) : theme_.base().with_bg(theme_.panel));

        std::vector<std::string> labels;
        labels.reserve(history_matches_.size());
        for (std::size_t const index : history_matches_) {
            labels.push_back(history_label(history_entries_.at(index).text));
        }

        int const max_rows = 10;
        int const count    = std::min<int>(static_cast<int>(labels.size()), max_rows);
        int       offset   = 0;
        if (history_cursor_ >= count) {
            offset = history_cursor_ - count + 1;
        }

        std::vector<styled_line> rows;
        if (labels.empty()) {
            std::string label = "(no matching history)";
            int const   used  = visible_width(label);
            if (used < content_w) {
                label.append(static_cast<std::size_t>(content_w - used), ' ');
            }
            styled_line line;
            line.append(label, theme_.dim().with_bg(theme_.panel));
            rows.push_back(std::move(line));
        } else {
            for (int row = 0; row < count; ++row) {
                std::string label =
                  clip_to_width(labels.at(static_cast<std::size_t>(offset) + static_cast<std::size_t>(row)), content_w);
                int const used = visible_width(label);
                if (used < content_w) {
                    label.append(static_cast<std::size_t>(content_w - used), ' ');
                }
                style const text_style =
                  offset + row == history_cursor_ ? theme_.base().with_bg(theme_.selection) : theme_.panel_style();
                styled_line line;
                line.append(label, text_style);
                rows.push_back(std::move(line));
            }
        }

        element content = box(direction::vertical, {text({query}, 1, 0), text(std::move(rows), 0, 1)}, 0, 1);
        content.pad_x   = 1;
        content.pad_y   = 1;

        element panel = box(direction::vertical, {std::move(content)}, 0, 1);
        panel.border  = true;
        panel.title   = "History";
        panel.st      = theme_.panel_style();

        int const panel_h = std::min(18, std::max(1, height - 4));
        int const pos_x   = (width - panel_w) / 2;
        int const pos_y   = (height - panel_h) / 2;
        layout(panel, rect{.x = pos_x, .y = pos_y, .w = panel_w, .h = panel_h});
        paint(panel, target);
    }

    void app::render(screen& target, int& cursor_x, int& cursor_y, bool& cursor_visible) {
        int const width  = target.width();
        int const height = target.height();
        if (width <= 0 || height <= 0) {
            cursor_visible = false;
            return;
        }

        spinner_ = (spinner_ + 1) % static_cast<int>(kSpinnerFrames.size());

        // Refresh the git badge at most every ~4 seconds (the loop renders at
        // ~30 fps) so libgit2 never runs on every frame.
        if (git_refresh_in_ <= 0) {
            refresh_git();
            git_refresh_in_ = kGitRefreshFrames;
        } else {
            --git_refresh_in_;
        }

        auto      header_view    = header_lines(width);
        int const header_h       = static_cast<int>(header_view.size());
        auto      status_view    = status_lines();
        int const status_h       = static_cast<int>(status_view.size());
        auto      composer_view  = composer_lines(width);
        int const composer_total = static_cast<int>(composer_view.size());
        int const composer_h     = std::clamp(composer_total, 3, 10);
        auto      script_view    = script_lines(std::max(1, width - 4));
        int const script_h       = static_cast<int>(script_view.size());
        auto      hint_view      = hint_lines(width);
        int const hint_h         = static_cast<int>(hint_view.size());
        int const body_h         = std::max(0, height - header_h - status_h - script_h - hint_h - composer_h);

        element header = text(std::move(header_view), header_h, 0);
        header.wrap    = false;
        header.st      = theme_.panel_style();

        auto transcript = transcript_lines(width, &last_line_hits_);
        max_scroll_     = std::max(0, static_cast<int>(transcript.size()) - body_h);

        // A drag held above or below the transcript scrolls it a few rows per
        // frame. The anchor moves with the text, so the selection keeps starting
        // at the same line while the view slides underneath it.
        if (selecting_ && overlay_ == overlay::none && body_h > 0) {
            int const top    = header_h;
            int const bottom = header_h + body_h - 1;
            int       delta  = 0;
            if (selection_focus_y_ < top) {
                delta = std::clamp(top - selection_focus_y_, 1, 4);
            } else if (selection_focus_y_ > bottom) {
                delta = -std::clamp(selection_focus_y_ - bottom, 1, 4);
            }
            if (delta != 0) {
                int const before     = scroll_;
                scroll_              = std::clamp(scroll_ + delta, 0, max_scroll_);
                selection_anchor_y_ += scroll_ - before;
            }
        }

        scroll_ = std::clamp(scroll_, 0, max_scroll_);
        if (scroll_ != last_scroll_) {
            redraw_      = true;
            last_scroll_ = scroll_;
        }

        // Remember where the transcript landed so a mouse selection can be
        // mapped back to its lines when the button is released.
        last_body_top_         = header_h;
        last_body_height_      = body_h;
        last_transcript_start_ = std::max(0, static_cast<int>(transcript.size()) - body_h - scroll_);
        last_transcript_       = transcript;

        element body     = text(std::move(transcript), 0, 1);
        body.scroll      = scroll_;
        body.bottom      = true;
        body.wrap        = false;
        element body_box = box(direction::vertical, {std::move(body)}, 0, 1);
        body_box.pad_x   = 0;
        body_box.st      = theme_.base();

        element script     = text(std::move(script_view), script_h, 0);
        element script_box = box(direction::vertical, {std::move(script)}, script_h, 0);
        script_box.pad_x   = 2;
        script_box.st      = theme_.panel_style();

        element hint = text(std::move(hint_view), hint_h, 0);
        hint.wrap    = false;
        hint.st      = theme_.base();

        // The composer is painted as a chat block: the accent bar is column 0,
        // the inset is two cells, so its text starts at column 3 and is
        // `width - 3` cells wide. The cursor must use the same origin and wrap
        // width as the painted text, otherwise it trails the insertion point.
        int const composer_content_w           = std::max(1, width - 3);
        auto const [cursor_row, cursor_column] = composer_.cursor_row_col(composer_content_w);
        // Keep the cursor line inside the clamped composer window. The first
        // painted line is the block's blank top padding, so the cursor sits on
        // view line `1 + cursor_row`.
        int composer_start                     = 0;
        if (composer_total > composer_h) {
            composer_start = std::clamp(1 + cursor_row - composer_h + 1, 0, composer_total - composer_h);
        }

        element composer = text(std::move(composer_view), composer_h, 0);
        composer.wrap    = false;
        composer.scroll  = composer_start;
        composer.st      = theme_.surface_style();

        element status = text(std::move(status_view), status_h, 0);
        status.st      = theme_.panel_style();

        std::vector<element> children;
        // A zero-height element is treated as flexible by `layout`, so an empty
        // header would steal half the body space and push the transcript into
        // the middle. Only add it when it actually has rows.
        if (header_h > 0) {
            children.push_back(std::move(header));
        }
        children.push_back(std::move(body_box));
        if (script_h > 0) {
            children.push_back(std::move(script_box));
        }
        if (hint_h > 0) {
            children.push_back(std::move(hint));
        }
        children.push_back(std::move(composer));
        children.push_back(std::move(status));

        element root = box(direction::vertical, std::move(children), height, 1);
        root.st      = theme_.base();
        layout(root, rect{.x = 0, .y = 0, .w = width, .h = height});
        paint(root, target);
        paint_selection(target);

        // The composer is painted as a chat block: the accent bar is column 0,
        // the inset is two cells, so its text starts at column 3 and is
        // `width - 3` cells wide. The cursor must use the same origin and wrap
        // width as the painted text, otherwise it trails the insertion point.
        int const composer_y = header_h + body_h + script_h + hint_h;
        cursor_x             = std::clamp(3 + cursor_column, 3, std::max(3, width - 1));
        cursor_y             = std::clamp(composer_y + 1 + cursor_row - composer_start,
                                          composer_y + 1,
                                          std::max(composer_y + 1, height - status_h - 1));
        cursor_visible       = overlay_ == overlay::none;

        build_completions(target, width, height, composer_y);
        build_overlay(target, width, height);
    }

    void app::build_overlay(screen& target, int width, int height) {
        switch (overlay_) {
            case overlay::palette: build_palette(target, width, height); return;
            case overlay::help: build_help(target, width, height); return;
            case overlay::permission: build_permission(target, width, height); return;
            case overlay::question: build_question(target, width, height); return;
            case overlay::sessions: build_sessions(target, width, height); return;
            case overlay::models: build_models(target, width, height); return;
            case overlay::themes: build_themes(target, width, height); return;
            case overlay::rename: build_rename(target, width, height); return;
            case overlay::context_menu: build_context(target, width, height); return;
            case overlay::history: build_history(target, width, height); return;
            case overlay::none: return;
        }
    }

    namespace {

        rect centered(int width, int height, int panel_width, int panel_height) {
            int const box_width  = std::min(panel_width, std::max(1, width - 4));
            int const box_height = std::min(panel_height, std::max(1, height - 4));
            return rect{.x = (width - box_width) / 2, .y = (height - box_height) / 2, .w = box_width, .h = box_height};
        }

        std::vector<styled_line> list_lines(
          std::vector<std::pair<std::string, std::string>> const& items,
          int                                                     selected,
          style const&                                            base,
          style const&                                            highlight,
          int                                                     width) {
            int label_col = 0;
            for (auto const& item : items) {
                label_col = std::max(label_col, visible_width(item.first));
            }
            label_col = std::min(label_col, std::max(4, width / 2));

            std::vector<styled_line> lines;
            for (std::size_t index = 0; index < items.size(); ++index) {
                std::string const label   = clip_to_width(items.at(index).first, label_col);
                int const         label_w = visible_width(label);
                int const         gap     = std::max(2, label_col - label_w + 2);
                int const         room    = std::max(0, width - 1 - label_w - gap);
                std::string const hint    = clip_to_width(items.at(index).second, room);

                std::string line;
                line += ' ';
                line += label;
                line.append(static_cast<std::size_t>(gap), ' ');
                line           += hint;
                int const used  = visible_width(line);
                if (used < width) {
                    line.append(static_cast<std::size_t>(width - used), ' ');
                }

                style const text_style = std::cmp_equal(index, selected) ? highlight : base;
                styled_line out;
                out.append(line, text_style);
                lines.push_back(std::move(out));
            }
            return lines;
        }

    } // namespace

    void app::build_completions(screen& target, int width, int height, int composer_y) {
        if (completions_.empty()) {
            return;
        }

        int const max_rows  = 8;
        int const count     = std::min<int>(static_cast<int>(completions_.size()), max_rows);
        int const panel_h   = count + 2;
        int const panel_w   = std::max(1, width - 2);
        int const content_w = std::max(1, panel_w - 2);

        // Keep the selected row visible when the list is scrolled.
        int offset = 0;
        if (completion_index_ >= count) {
            offset = completion_index_ - count + 1;
        }

        std::vector<std::pair<std::string, std::string>> rows;
        rows.reserve(static_cast<std::size_t>(count));
        for (int i = 0; i < count; ++i) {
            auto const& item = completions_.at(static_cast<std::size_t>(offset) + static_cast<std::size_t>(i));
            rows.emplace_back(item.label, item.detail);
        }

        element content = text(
          list_lines(rows,
                     completion_index_ - offset,
                     theme_.panel_style(),
                     theme_.base().with_bg(theme_.selection),
                     content_w),
          0,
          1);

        element panel = box(direction::vertical, {std::move(content)}, panel_h, 0);
        panel.border  = true;
        panel.title   = completion_title_;
        panel.st      = theme_.panel_style();

        int pos_y = composer_y - panel_h;
        if (pos_y < 1) {
            pos_y = std::min(composer_y + 1, std::max(0, height - panel_h));
        }
        layout(panel, rect{.x = 1, .y = pos_y, .w = panel_w, .h = panel_h});
        paint(panel, target);
    }

    void app::build_palette(screen& target, int width, int height) {
        auto const                                       items = filtered_commands();
        std::vector<std::pair<std::string, std::string>> rows;
        rows.reserve(items.size());
        for (auto const& item : items) {
            rows.emplace_back(item.label, item.hint);
        }

        int const   panel_w = std::min(70, width - 4);
        styled_line query;
        query.append("> ", theme_.accent_style().with_bg(theme_.panel));
        query.append(palette_query_.empty() ? "type to filter" : palette_query_,
                     palette_query_.empty() ? theme_.dim().with_bg(theme_.panel) : theme_.base().with_bg(theme_.panel));

        element content = box(
          direction::vertical,
          {
            text({query}, 1, 0),
            text(list_lines(rows,
                            palette_index_,
                            theme_.panel_style(),
                            theme_.base().with_bg(theme_.selection),
                            panel_w - 4),
                 0,
                 1),
          },
          0,
          1);
        content.pad_x = 1;
        content.pad_y = 1;

        element panel = box(direction::vertical, {std::move(content)}, 0, 1);
        panel.border  = true;
        panel.title   = "Commands";
        panel.st      = theme_.panel_style();
        layout(panel, centered(width, height, panel_w, kPalettePanelHeight));
        paint(panel, target);
    }

    void app::build_help(screen& target, int width, int height) {
        std::vector<std::pair<std::string, std::string>> const rows{
          {               "Ctrl+P",            "command palette"},
          {               "Ctrl+R",             "search history"},
          {               "Ctrl+N",                "new session"},
          {             "Ctrl+Tab",                   "next tab"},
          {       "Ctrl+Shift+Tab",               "previous tab"},
          {               "Ctrl+O",                   "sessions"},
          {               "Ctrl+M",               "model picker"},
          {            "Shift+Tab",               "switch agent"},
          {               "Ctrl+L",           "clear transcript"},
          {             "Ctrl+C/D",      "clear / cancel / quit"},
          {              "Esc Esc",             "interrupt turn"},
          {"Enter/Alt/Shift+Enter",             "send / newline"},
          {               "Ctrl+J",           "newline fallback"},
          {   "Alt/Ctrl+Backspace",           "delete last word"},
          {                  "Tab",          "accept completion"},
          {                "/ @ .", "complete command/file/tool"},
          {            "PgUp/PgDn",          "scroll transcript"},
          {               "Ctrl+E",               "toggle folds"},
          {        "Ctrl+Home/End",               "top / bottom"},
          {                 "Drag",         "select + copy text"},
          {                 "Edge",           "drag auto-scroll"},
          {          "Right-click",             "selection menu"},
          {                  "Esc",              "close overlay"},
        };

        element content =
          box(direction::vertical,
              {text(list_lines(rows, -1, theme_.panel_style(), theme_.panel_style(), kHelpContentWidth), 0, 1)},
              0,
              1);
        content.pad_x = 1;
        content.pad_y = 1;

        element panel = box(direction::vertical, {std::move(content)}, 0, 1);
        panel.border  = true;
        panel.title   = "Keys";
        panel.st      = theme_.panel_style();
        layout(panel, centered(width, height, kHelpPanelWidth, kHelpPanelHeight));
        paint(panel, target);
    }

    void app::build_permission(screen& target, int width, int height) {
        std::vector<std::pair<std::string, std::string>> rows;
        rows.reserve(permission_.options.size());
        for (auto const& option : permission_.options) {
            rows.emplace_back(option.name.empty() ? option.id : option.name, option.kind);
        }

        std::vector<styled_line> header;
        header.push_back(make_line(permission_.title.empty() ? "Permission required" : permission_.title,
                                   theme_.base().with_fg(theme_.tool).with_attrs(attr_bold).with_bg(theme_.panel)));
        if (!permission_.name.empty()) {
            header.push_back(make_line("tool: " + permission_.name, theme_.dim().with_bg(theme_.panel)));
        }
        if (!permission_.raw_input.is_null()) {
            std::string input = permission_.raw_input.dump();
            if (input.size() > kPermissionInputLimit) {
                input = input.substr(0, kPermissionInputLimit) + "…";
            }
            header.push_back(make_line(input, theme_.code_style()));
        }

        element content = box(
          direction::vertical,
          {
            text(header, 0, 0),
            text(list_lines(rows,
                            overlay_index_,
                            theme_.panel_style(),
                            theme_.base().with_bg(theme_.selection),
                            kPermissionContentWidth),
                 0,
                 1),
          },
          0,
          1);
        content.pad_x = 1;
        content.pad_y = 1;

        element panel = box(direction::vertical, {std::move(content)}, 0, 1);
        panel.border  = true;
        panel.title   = "Permission";
        panel.st      = theme_.panel_style();
        layout(panel, centered(width, height, kPermissionPanelWidth, kPermissionPanelHeight));
        paint(panel, target);
    }

    void app::build_question(screen& target, int width, int height) {
        if (!has_question_ || question_index_ < 0 || std::cmp_greater_equal(question_index_, question_.items.size())) {
            return;
        }
        auto const& item   = question_.items.at(static_cast<std::size_t>(question_index_));
        auto const& chosen = question_selected_.at(static_cast<std::size_t>(question_index_));

        std::vector<styled_line> header;
        header.push_back(make_line(item.header.empty() ? "Question" : item.header,
                                   theme_.base().with_fg(theme_.tool).with_attrs(attr_bold).with_bg(theme_.panel)));
        header.push_back(make_line(item.question, theme_.base().with_bg(theme_.panel)));

        std::vector<std::pair<std::string, std::string>> rows;
        for (auto const& option : item.options) {
            std::string label = option.label;
            if (item.multiple) {
                bool const enabled = std::ranges::find(chosen, option.label) != chosen.end();
                label.insert(0, enabled ? "[x] " : "[ ] ");
            }
            rows.emplace_back(std::move(label), option.description);
        }
        if (item.multiple) {
            rows.emplace_back("Done", "confirm the selection");
        }
        rows.emplace_back("Type your own answer", "free-form text");

        std::vector<styled_line> body = list_lines(
          rows,
          question_cursor_,
          theme_.panel_style(),
          theme_.base().with_bg(theme_.selection),
          kQuestionContentWidth);
        if (question_typing_) {
            body.push_back(make_line("answer: " + question_input_.text() + "_", theme_.base().with_bg(theme_.panel)));
        }
        body.push_back(make_line("Enter select · Esc cancel", theme_.dim().with_bg(theme_.panel)));

        element content = box(direction::vertical, {text(header, 0, 0), text(body, 0, 1)}, 0, 1);
        content.pad_x   = 1;
        content.pad_y   = 1;

        element panel = box(direction::vertical, {std::move(content)}, 0, 1);
        panel.border  = true;
        panel.title   = "Question";
        panel.st      = theme_.panel_style();
        layout(panel, centered(width, height, kQuestionPanelWidth, kQuestionPanelHeight));
        paint(panel, target);
    }

    void app::build_sessions(screen& target, int width, int height) {
        std::vector<std::pair<std::string, std::string>> rows;
        rows.reserve(sessions_.size());
        for (auto const& item : sessions_) {
            std::string title = item.title;
            if (title.empty()) {
                title = item.id.empty() ? std::string("(untitled)") : item.id.substr(0, kShortIdLength);
            }
            std::string hint = relative_time(item.updated);
            if (!item.cwd.empty()) {
                hint += " · " + fs::short_path(item.cwd, kSessionsPathWidth);
            }
            rows.emplace_back(std::move(title), std::move(hint));
        }
        if (rows.empty()) {
            rows.emplace_back("(no saved sessions)", "");
        }

        element content = box(
          direction::vertical,
          {
            text(list_lines(rows,
                            overlay_index_,
                            theme_.panel_style(),
                            theme_.base().with_bg(theme_.selection),
                            kSessionsContentWidth),
                 0,
                 1),
            text({make_line("Enter load · r rename · n new · Esc close", theme_.dim().with_bg(theme_.panel))}, 1, 0),
          },
          0,
          1);
        content.pad_x = 1;
        content.pad_y = 1;

        element panel = box(direction::vertical, {std::move(content)}, 0, 1);
        panel.border  = true;
        panel.title   = "Sessions";
        panel.st      = theme_.panel_style();
        layout(panel, centered(width, height, kSessionsPanelWidth, kSessionsPanelHeight));
        paint(panel, target);
    }

    void app::build_rename(screen& target, int width, int height) {
        std::string shown = rename_.text();
        if (shown.empty()) {
            shown = "(untitled)";
        }
        shown = clip_to_width(shown, kRenameContentWidth);

        element content = box(
          direction::vertical,
          {
            text({make_line("Session title", theme_.dim().with_bg(theme_.panel))}, 1, 0),
            text({make_line(shown, theme_.base().with_bg(theme_.panel))}, 1, 0),
            text({make_line("Enter save · Esc cancel", theme_.dim().with_bg(theme_.panel))}, 1, 0),
          },
          0,
          1);
        content.pad_x = 1;
        content.pad_y = 1;

        element panel = box(direction::vertical, {std::move(content)}, 0, 1);
        panel.border  = true;
        panel.title   = "Rename session";
        panel.st      = theme_.panel_style();
        layout(panel, centered(width, height, kRenamePanelWidth, kRenamePanelHeight));
        paint(panel, target);
    }

    void app::build_models(screen& target, int width, int height) {
        std::vector<std::pair<std::string, std::string>> rows;
        rows.reserve(models_.size());
        for (auto const& model : models_) {
            rows.emplace_back(model, model == model_ ? "current" : "");
        }
        if (rows.empty()) {
            rows.emplace_back(provider_.empty() ? "(chain mode — relaunch with --provider NAME)"
                                                : "(no models — check provider credentials)",
                              "");
        }

        element content = box(
          direction::vertical,
          {
            text(list_lines(rows,
                            overlay_index_,
                            theme_.panel_style(),
                            theme_.base().with_bg(theme_.selection),
                            kModelsContentWidth),
                 0,
                 1),
            text({make_line("Enter select · Esc close", theme_.dim().with_bg(theme_.panel))}, 1, 0),
          },
          0,
          1);
        content.pad_x = 1;
        content.pad_y = 1;

        element panel = box(direction::vertical, {std::move(content)}, 0, 1);
        panel.border  = true;
        panel.title   = "Model — " + provider_;
        panel.st      = theme_.panel_style();
        layout(panel, centered(width, height, kModelsPanelWidth, kModelsPanelHeight));
        paint(panel, target);
    }

    void app::build_themes(screen& target, int width, int height) {
        std::vector<std::pair<std::string, std::string>> rows;
        auto const&                                      themes = all_themes();
        rows.reserve(themes.size());
        for (auto const& theme_item : themes) {
            std::string hint(theme_item.description);
            if (theme_item.name == theme_name_) {
                hint += " · current";
            }
            rows.emplace_back(std::string(theme_item.name), std::move(hint));
        }

        element content = box(
          direction::vertical,
          {
            text(list_lines(rows,
                            overlay_index_,
                            theme_.panel_style(),
                            theme_.base().with_bg(theme_.selection),
                            kThemesContentWidth),
                 0,
                 1),
            text({make_line("Enter select · ↑/↓ preview · Esc cancel", theme_.dim().with_bg(theme_.panel))}, 1, 0),
          },
          0,
          1);
        content.pad_x = 1;
        content.pad_y = 1;

        element panel = box(direction::vertical, {std::move(content)}, 0, 1);
        panel.border  = true;
        panel.title   = "Theme";
        panel.st      = theme_.panel_style();
        layout(panel, centered(width, height, kThemesPanelWidth, kThemesPanelHeight));
        paint(panel, target);
    }

} // namespace dana::tui
