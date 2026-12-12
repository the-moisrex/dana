#include "app.hpp"

#include "../../core/fs.hpp"
#include "../../core/git.hpp"
#include "../../core/state.hpp"
#include "../../core/strings.hpp"
#include "../markdown/markdown.hpp"
#include "../text.hpp"
#include "../ui/fuzzy.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <ranges>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

namespace dana::tui {

    namespace {

        using dana::text::trim_view;

        // The first word of a command label, lowercased: "New session" -> "new",
        // "Clear transcript" -> "clear". Used as the `/slug` autocomplete token.
        std::string command_slug(std::string_view label) {
            auto const  end = label.find_first_of(" \t");
            std::string out(label.substr(0, end));
            for (char& c : out) {
                c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            }
            return out;
        }

        // Capitalize the first byte of a label so the badge reads "Build"
        // instead of the registry's lowercase "build".
        std::string capitalize_first(std::string_view text) {
            std::string out(text);
            if (!out.empty()) {
                out.front() = static_cast<char>(std::toupper(static_cast<unsigned char>(out.front())));
            }
            return out;
        }

        // A compact age for the session list: "just now", "5m ago", "3h ago",
        // "2d ago", then an absolute date.
        std::string relative_time(double epoch) {
            auto const now  = std::time(nullptr);
            auto const then = static_cast<std::time_t>(epoch);
            double     diff = std::difftime(now, then);
            if (diff < 0) {
                diff = 0;
            }
            if (diff < 60) {
                return "just now";
            }
            if (diff < 3600) {
                return std::to_string(static_cast<int>(diff / 60)) + "m ago";
            }
            if (diff < 86'400) {
                return std::to_string(static_cast<int>(diff / 3600)) + "h ago";
            }
            if (diff < 86'400 * 7) {
                return std::to_string(static_cast<int>(diff / 86'400)) + "d ago";
            }
            std::tm tm{};
            localtime_r(&then, &tm);
            char buffer[32] = {};
            std::strftime(buffer, sizeof(buffer), "%Y-%m-%d", &tm);
            return buffer;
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
            for (char32_t const cp : decode_utf8(text)) {
                int const width = codepoint_width(cp);
                if (used + width > columns - 1) {
                    break;
                }
                out  += encode_utf8(cp);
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
        void append_clipped(styled_line& row, std::string_view text, style const& st, int columns) {
            if (columns <= 0) {
                return;
            }
            if (visible_width(text) <= columns) {
                row.append(text, st);
                return;
            }
            std::string out;
            int         used = 0;
            for (char32_t const cp : decode_utf8(text)) {
                int const width = codepoint_width(cp);
                if (used + width > columns) {
                    break;
                }
                out  += encode_utf8(cp);
                used += width;
            }
            row.append(out, st);
        }

        // Append one line of a chat block: a colored bar in the first column, a
        // left inset, the content, and a fill to the right edge.
        void push_block_line(
          std::vector<styled_line>& out,
          styled_line const&        content,
          int                       width,
          style const&              background,
          style const&              bar,
          int                       inset) {
            int const   inner = std::max(1, width - 1 - inset);
            styled_line row;
            row.append("▌", bar);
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
          bool                      wrap_content = true) {
            int const inner = std::max(1, width - 1 - inset);
            if (wrap_content) {
                content = wrap_lines(content, inner);
            }
            push_block_line(out, styled_line{}, width, background, bar, inset);
            for (auto const& line : content) {
                push_block_line(out, line, width, background, bar, inset);
            }
            push_block_line(out, styled_line{}, width, background, bar, inset);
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
            for (char const c : value) {
                if (c == '\'') {
                    out += "'\\''";
                } else {
                    out += c;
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
            for (char const c : text) {
                if (escaped) {
                    current += c;
                    escaped  = false;
                    have     = true;
                    continue;
                }
                if (in_double && c == '\\') {
                    escaped = true;
                    continue;
                }
                if (!in_double && c == '\'') {
                    in_single = !in_single;
                    have      = true;
                    continue;
                }
                if (!in_single && c == '"') {
                    in_double = !in_double;
                    have      = true;
                    continue;
                }
                if (!in_single && !in_double && std::isspace(static_cast<unsigned char>(c)) != 0) {
                    flush();
                    continue;
                }
                current += c;
                have     = true;
            }
            flush();
            return tokens;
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

        styled_line make_line(std::string_view text, style const& st) {
            styled_line out;
            out.append(text, st);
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
            static constexpr char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
            std::string           out;
            out.reserve(((data.size() + 2) / 3) * 4);
            std::size_t index = 0;
            while (index + 3 <= data.size()) {
                std::uint32_t const value =
                  (static_cast<std::uint8_t>(data[index]) << 16U) | (static_cast<std::uint8_t>(data[index + 1]) << 8U) |
                  static_cast<std::uint8_t>(data[index + 2]);
                out   += alphabet[(value >> 18U) & 63U];
                out   += alphabet[(value >> 12U) & 63U];
                out   += alphabet[(value >> 6U) & 63U];
                out   += alphabet[value & 63U];
                index += 3;
            }
            std::size_t const remaining = data.size() - index;
            if (remaining == 1) {
                std::uint32_t const value  = static_cast<std::uint8_t>(data[index]) << 16U;
                out                       += alphabet[(value >> 18U) & 63U];
                out                       += alphabet[(value >> 12U) & 63U];
                out                       += "==";
            } else if (remaining == 2) {
                std::uint32_t const value =
                  (static_cast<std::uint8_t>(data[index]) << 16U) | (static_cast<std::uint8_t>(data[index + 1]) << 8U);
                out += alphabet[(value >> 18U) & 63U];
                out += alphabet[(value >> 12U) & 63U];
                out += alphabet[(value >> 6U) & 63U];
                out += '=';
            }
            return out;
        }

        // The badge colour for an agent. Presentation lives in the client, so the
        // registry carries no style token: the built-ins get a hand-picked colour
        // and anything else gets a stable mid-tone derived from its name. A fixed
        // FNV-1a hash (not `std::hash`) keeps the colour identical across builds
        // and standard libraries.
        [[nodiscard]] color agent_color_for(std::string_view name) {
            struct known {
                std::string_view name;
                std::uint8_t     red;
                std::uint8_t     green;
                std::uint8_t     blue;
            };

            static constexpr std::array<known, 3> palette{
              {
               {.name = "plain", .red = 0xa9, .green = 0xb1, .blue = 0xd6},
               {.name = "plan", .red = 0xe0, .green = 0xaf, .blue = 0x68},
               {.name = "build", .red = 0x7a, .green = 0xa2, .blue = 0xf7},
               },
            };
            for (auto const& item : palette) {
                if (item.name == name) {
                    return color::rgb(item.red, item.green, item.blue);
                }
            }

            // FNV-1a, fixed here rather than `std::hash` so a name maps to the
            // same colour across builds and standard libraries.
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
            // Keep every channel in a readable mid-tone range.
            auto const channel = [&hash](unsigned shift) {
                return static_cast<std::uint8_t>(kChannelFloor + ((hash >> shift) & kChannelSpan));
            };
            return color::rgb(channel(0U), channel(kChannelShift), channel(2U * kChannelShift));
        }

        // Slice a UTF-8 string by display columns: [start, end). A wide glyph is
        // kept when any of its cells falls inside the range.
        std::string slice_columns(std::string_view text, int start_column, int end_column) {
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

        std::string pad_to_width(std::string const& text, int columns) {
            int const width = visible_width(text);
            if (width >= columns) {
                return text;
            }
            return text + std::string(static_cast<std::size_t>(columns - width), ' ');
        }

        // A `.read` listing is a header followed by `N: content` rows. Markdown
        // would join those rows into one paragraph, so detect the shape and
        // render the body preformatted instead.
        bool is_numbered_line(std::string_view line) {
            std::size_t index = 0;
            while (index < line.size() && line[index] == ' ') {
                ++index;
            }
            std::size_t const digits = index;
            while (index < line.size() && std::isdigit(static_cast<unsigned char>(line[index])) != 0) {
                ++index;
            }
            return index > digits && index < line.size() && line[index] == ':';
        }

        bool is_numbered_listing(std::vector<std::string> const& raw) {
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
        }

        std::vector<styled_line>
        render_numbered_listing(std::vector<std::string> const& raw, int width, markdown_theme const& md) {
            std::vector<styled_line> out;
            std::size_t              first = 0;
            while (first < raw.size() && !is_numbered_line(raw[first])) {
                if (!trim_view(raw[first]).empty()) {
                    auto header = render_markdown(raw[first], width, md);
                    out.insert(out.end(), header.begin(), header.end());
                }
                ++first;
            }
            std::string body;
            for (std::size_t index = first; index < raw.size(); ++index) {
                body += raw[index];
                body += '\n';
            }
            auto rendered = render_preformatted(body, width, md);
            out.insert(out.end(), rendered.begin(), rendered.end());
            return out;
        }

        // Command output (`.list`, `.cli`, ...) is not AI prose. Tab-separated
        // rows (what `prompt list` prints when piped) become a two-column table
        // with wrapped descriptions; a numbered listing keeps its line breaks;
        // anything else is rendered as Markdown.
        std::vector<styled_line>
        render_output(std::string const& text, int width, markdown_theme const& md, theme const& th) {
            auto const raw = split_newlines(text);

            if (is_numbered_listing(raw)) {
                return render_numbered_listing(raw, width, md);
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
                return render_markdown(text, width, md);
            }

            int name_w = 0;
            for (auto const& [name, description] : rows) {
                (void) description;
                name_w = std::max(name_w, visible_width(name));
            }
            name_w           = std::clamp(name_w, 4, std::max(4, width / 3));
            int const desc_w = std::max(1, width - name_w - 2);

            style const name_style = th.accent_style().with_attrs(attr_bold);
            style const head_style = th.accent_style().with_attrs(attr_bold);
            style const rule_style = th.dim();

            std::vector<styled_line> out;
            styled_line              header;
            header.append(pad_to_width("Prompt", name_w) + "  ", head_style);
            header.append("Description", head_style);
            out.push_back(std::move(header));

            styled_line rule;
            rule.append(repeat(U'─', std::max(1, width)), rule_style);
            out.push_back(std::move(rule));

            for (auto const& [name, description] : rows) {
                auto desc_lines = wrap_lines({make_line(description, md.base)}, desc_w);
                if (desc_lines.empty()) {
                    desc_lines.emplace_back();
                }
                for (std::size_t index = 0; index < desc_lines.size(); ++index) {
                    styled_line row;
                    if (index == 0) {
                        row.append(pad_to_width(clip_to_width(name, name_w), name_w) + "  ", name_style);
                    } else {
                        row.append(std::string(static_cast<std::size_t>(name_w + 2), ' '), md.base);
                    }
                    for (auto const& span : desc_lines[index].spans) {
                        row.append(span.text, span.st);
                    }
                    out.push_back(std::move(row));
                }
            }
            if (!footer.empty()) {
                out.emplace_back();
                for (auto const& line : footer) {
                    out.push_back(make_line(line, th.dim()));
                }
            }
            return out;
        }

    } // namespace

    app::app(terminal_session& term, acp::client& client, app_options options)
      : term_(&term),
        client_(&client),
        options_(std::move(options)),
        theme_(make_theme()),
        provider_(options_.provider),
        model_(options_.model),
        agent_(options_.agent) {
        // Seed the agent list so the selector works before `initialize` (and in
        // tests, which construct the app without spawning the engine). The ACP
        // replaces this with its registry in `start`.
        agents_ = {
          {"plain", "plain",                      "One turn, no tools"},
          { "plan",  "plan",                "Read-only planning agent"},
          {"build", "build", "Full coding agent with read/write tools"},
        };
        update_agent_index();
        commands_.push_back(command{"New session", "Ctrl+N", [this] {
                                        new_session();
                                    }});
        commands_.push_back(command{"Sessions", "Ctrl+O", [this] {
                                        open_sessions();
                                    }});
        commands_.push_back(command{"Rename session", "edit title", [this] {
                                        open_rename();
                                    }});
        commands_.push_back(command{"Model", "Ctrl+M", [this] {
                                        open_models();
                                    }});
        commands_.push_back(command{"Agent", "Shift+Tab", [this] {
                                        cycle_agent();
                                    }});
        commands_.push_back(command{"Help", "?", [this] {
                                        open_help();
                                    }});
        commands_.push_back(command{"Clear transcript", "Ctrl+L", [this] {
                                        // Clearing is durable: reset the agent's
                                        // chain state too, or the next turn would
                                        // replay the old script.
                                        if (!busy_ && !session_id_.empty()) {
                                            std::string error;
                                            (void) client_->reset_session(session_id_, error);
                                        }
                                        clear_transcript();
                                        scroll_ = 0;
                                        status_ = "cleared";
                                    }});
        commands_.push_back(command{"Cancel turn", "Ctrl+C", [this] {
                                        if (busy_ && !session_id_.empty()) {
                                            std::string error;
                                            (void) client_->cancel(session_id_, error);
                                        }
                                    }});
        commands_.push_back(command{"Mouse capture", "wheel + drag-select", [this] {
                                        mouse_ = !mouse_;
                                        term_->set_mouse(mouse_);
                                        status_ = mouse_ ? "mouse capture on · wheel scrolls, drag selects + copies"
                                                         : "mouse capture off · native selection works";
                                    }});
        commands_.push_back(command{"Quit", "Ctrl+D", [this] {
                                        quit_ = true;
                                    }});
    }

    bool app::start(std::string& error) {
        // The engine advertises its agents in `initialize`; pick them up before
        // the first render so Shift+Tab cycles the real registry.
        refresh_agents();

        // Command history is derived from the stored turns, so there is no
        // separate history file to load or save.
        load_history();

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
        client_->set_on_prompt_done([this](bool ok, std::string const& reason, std::string const& message) {
            on_prompt_done(ok, reason, message);
        });
        client_->set_on_log([this](std::string_view text) {
            on_log(text);
        });

        restore_workspace();
        if (tabs_.empty()) {
            auto const id = client_->new_session(options_.cwd, error, agent_);
            if (!id) {
                add_entry(entry_kind::error, error);
                status_ = "no session";
                return true;
            }
            session_id_ = *id;
            session_title_.clear();
            tab value;
            value.session_id = *id;
            value.agent      = agent_;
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
        if (!session_id_.empty()) {
            std::string error;
            (void) client_->close_session(session_id_, error);
        }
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

    void app::add_entry(entry_kind kind, std::string text, std::string title, std::string status, std::string id) {
        entry value;
        value.kind   = kind;
        value.text   = std::move(text);
        value.title  = std::move(title);
        value.status = std::move(status);
        value.id     = std::move(id);
        transcript_.push_back(std::move(value));
    }

    app::entry* app::find_entry(std::string const& id) {
        for (auto& it : std::views::reverse(transcript_)) {
            if (it.id == id) {
                return &it;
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

    void app::load_files() {
        if (files_loaded_) {
            return;
        }
        files_loaded_ = true;

        namespace fs = std::filesystem;
        std::error_code ec;
        fs::path const  root = fs::current_path(ec);
        if (ec) {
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

            std::error_code        dir_ec;
            fs::directory_iterator it(dir, fs::directory_options::skip_permission_denied, dir_ec);
            if (dir_ec) {
                continue;
            }
            for (auto const& item : it) {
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

        std::sort(out.begin(), out.end());
        files_ = std::move(out);
    }

    void app::load_line_completions(std::string const& current, std::vector<std::string> const& prior) {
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

        std::FILE* const pipe = ::popen(cmdline.c_str(), "r");
        if (pipe == nullptr) {
            return;
        }

        char buffer[4096];
        while (std::fgets(buffer, static_cast<int>(sizeof(buffer)), pipe) != nullptr) {
            std::string line(buffer);
            while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) {
                line.pop_back();
            }
            std::size_t const separator   = line.find('\t');
            std::string       value       = separator == std::string::npos ? line : line.substr(0, separator);
            auto const        description = separator == std::string::npos ? std::string{} : line.substr(separator + 1);
            if (value.empty()) {
                continue;
            }
            completions_.push_back(completion_item{std::move(value), clip_to_width(description, 60), {}});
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
            char const c = text[start - 1];
            if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
                break;
            }
            --start;
        }
        std::size_t end = cursor;
        while (end < text.size()) {
            char const c = text[end];
            if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
                break;
            }
            ++end;
        }

        completion_start_ = start;
        completion_end_   = end;

        std::string const token = text.substr(start, cursor - start);

        if (!token.empty() && token.front() == '/') {
            // Slash commands only make sense at the start of a line.
            std::size_t p = start;
            while (p > 0 && (text[p - 1] == ' ' || text[p - 1] == '\t')) {
                --p;
            }
            bool const line_start = p == 0 || text[p - 1] == '\n';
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
                    ranked.emplace_back(result.score, completion_item{cmd.label, cmd.hint, "/" + slug});
                }
            }
            std::sort(ranked.begin(), ranked.end(), [](auto const& lhs, auto const& rhs) {
                return lhs.first > rhs.first;
            });
            for (auto const& [score, item] : ranked) {
                (void) score;
                completions_.push_back(item);
                if (completions_.size() >= 8) {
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
                    ranked.emplace_back(result.score, completion_item{file, {}, "@" + file});
                }
            }
            std::sort(ranked.begin(), ranked.end(), [](auto const& lhs, auto const& rhs) {
                return lhs.first > rhs.first;
            });
            for (auto const& [score, item] : ranked) {
                (void) score;
                completions_.push_back(item);
                if (completions_.size() >= 8) {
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
        std::string insert = completions_[static_cast<std::size_t>(index)].insert;
        if (completion_source_ == completion_source::command || completion_source_ == completion_source::line) {
            // A directory candidate keeps the path open for the next segment.
            bool const directory = completion_source_ == completion_source::line &&
                                   completions_[static_cast<std::size_t>(index)].detail == "directory";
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
        if (overlay_ != overlay::none) {
            return handle_overlay_key(event);
        }
        return handle_chat_key(event);
    }

    bool app::handle_overlay_key(key_event const& event) {
        if (event.kind == key_kind::escape) {
            if (overlay_ == overlay::permission && has_permission_) {
                client_->respond_permission(permission_.id, "reject-once");
                has_permission_ = false;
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
                    if (!items.empty() && palette_index_ >= 0 && palette_index_ < static_cast<int>(items.size())) {
                        auto action = items[static_cast<std::size_t>(palette_index_)].action;
                        overlay_    = overlay::none;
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
                        overlay_index_ < static_cast<int>(permission_.options.size()))
                    {
                        auto const option = permission_.options[static_cast<std::size_t>(overlay_index_)].id;
                        client_->respond_permission(permission_.id, option);
                        has_permission_ = false;
                        overlay_        = overlay::none;
                    }
                    return true;
                }
                return true;
            }
            case overlay::sessions: {
                if (event.kind == key_kind::up) {
                    overlay_index_ = std::max(0, overlay_index_ - 1);
                    if (!sessions_.empty()) {
                        preview_session(sessions_[static_cast<std::size_t>(overlay_index_)].id);
                    }
                    return true;
                }
                if (event.kind == key_kind::down) {
                    overlay_index_ = std::min(std::max(0, static_cast<int>(sessions_.size()) - 1), overlay_index_ + 1);
                    if (!sessions_.empty()) {
                        preview_session(sessions_[static_cast<std::size_t>(overlay_index_)].id);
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
                    if (!busy_ && overlay_index_ >= 0 && overlay_index_ < static_cast<int>(sessions_.size())) {
                        auto const id = sessions_[static_cast<std::size_t>(overlay_index_)].id;
                        overlay_      = overlay::none;
                        clear_preview();
                        load_session(id);
                        open_rename();
                    }
                    return true;
                }
                if (event.kind == key_kind::enter) {
                    if (overlay_index_ >= 0 && overlay_index_ < static_cast<int>(sessions_.size())) {
                        auto const id = sessions_[static_cast<std::size_t>(overlay_index_)].id;
                        overlay_      = overlay::none;
                        clear_preview();
                        load_session(id);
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
                    if (overlay_index_ >= 0 && overlay_index_ < static_cast<int>(models_.size())) {
                        auto const model = models_[static_cast<std::size_t>(overlay_index_)];
                        overlay_         = overlay::none;
                        restart_agent(model);
                    }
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
                    rename_.backspace();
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
                            if (row >= 0 && row < static_cast<int>(context_items().size())) {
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

        if (ctrl && event.kind == key_kind::tab) {
            next_tab();
            return true;
        }
        if (ctrl && event.kind == key_kind::backtab) {
            previous_tab();
            return true;
        }
        // Plain Shift+Tab (the terminal sends `CSI Z`, decoded as `backtab`
        // with no modifier) cycles the active agent.
        if (!ctrl && event.kind == key_kind::backtab) {
            cycle_agent();
            return true;
        }

        if (ctrl) {
            switch (event.ch) {
                case U'p': open_palette(); return true;
                case U'n': new_session(); return true;
                case U't': new_session(); return true;
                case U'w': close_tab(active_tab_); return true;
                case U'o': open_sessions(); return true;
                case U'm': open_models(); return true;
                case U'r': open_history_search(); return true;
                case U'j':
                    // Ctrl+J is the portable newline fallback when the terminal
                    // cannot distinguish Shift+Enter from Enter.
                    composer_.newline();
                    refresh_completions();
                    return true;
                case U'l':
                    if (!busy_ && !session_id_.empty()) {
                        std::string error;
                        (void) client_->reset_session(session_id_, error);
                    }
                    clear_transcript();
                    scroll_ = 0;
                    status_ = "cleared";
                    return true;
                case U'c':
                    if (busy_ && !session_id_.empty()) {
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
            if (tab_bar_y_ >= 0 && mouse.y == tab_bar_y_) {
                if (mouse.wheel) {
                    int const max_first = std::max(0, static_cast<int>(tabs_.size()) - 1);
                    tab_first_          = std::clamp(tab_first_ - mouse.wheel_dir, 0, max_first);
                    return true;
                }
                if (mouse.button == 0 && mouse.press && !mouse.motion) {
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
                } else if (mouse.press) {
                    // Only the transcript is selectable; a click elsewhere just
                    // drops any old highlight.
                    if (mouse.y >= last_body_top_ && mouse.y < last_body_top_ + last_body_height_) {
                        begin_selection(mouse.x, mouse.y);
                    } else {
                        clear_selection();
                    }
                } else {
                    update_selection(mouse.x, mouse.y);
                    finish_selection();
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
                (void) composer_.backspace();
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
            case key_kind::page_up: scroll_ = std::min(max_scroll_, scroll_ + 5); return true;
            case key_kind::page_down: scroll_ = std::max(0, scroll_ - 5); return true;
            case key_kind::paste:
                composer_.insert(event.paste);
                refresh_completions();
                return true;
            case key_kind::character:
                if (!ctrl) {
                    composer_.insert(encode_utf8(event.ch));
                    refresh_completions();
                }
                return true;
            case key_kind::escape: dismiss_completions(); return true;
            default: return true;
        }
    }

    void app::submit() {
        if (busy_) {
            return;
        }
        std::string text = composer_.text();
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

        // Give an untitled session a deterministic title from its first real
        // submission, so the tab strip and list are useful immediately.
        if (session_title_.empty()) {
            session_title_ = text::title_from_input(text);
            if (!session_title_.empty() && active_tab_ >= 0 && active_tab_ < static_cast<int>(tabs_.size())) {
                tabs_[static_cast<std::size_t>(active_tab_)].title = session_title_;
            }
        }

        add_entry(entry_kind::user, text);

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
        }
        if (!client_->send_prompt(session_id_, text, error)) {
            add_entry(entry_kind::error, error);
            return;
        }
        busy_   = true;
        status_ = "thinking…";
    }

    void app::record_history(std::string const& text) {
        // The durable copy is the turn the agent stores; this only keeps the
        // in-session completion list current.
        composer_.history_add(text);
    }

    void app::load_history() {
        if (options_.cwd.empty()) {
            return;
        }
        state::turn_filter filter;
        filter.directory = options_.cwd;
        filter.limit     = 500;
        std::string error;
        auto        turns = state::list_turns(filter, error);
        // Newest first from the store; the composer wants oldest first.
        for (auto it = turns.rbegin(); it != turns.rend(); ++it) {
            if (!it->input.empty()) {
                composer_.history_add(it->input);
            }
        }
    }

    void app::open_history_search() {
        dismiss_completions();
        overlay_ = overlay::history;
        history_query_.clear();
        history_cursor_ = 0;
        refresh_history_matches();
    }

    void app::refresh_history_matches() {
        history_matches_.clear();
        auto const&                              entries = composer_.history();
        std::vector<std::pair<int, std::size_t>> scored;
        scored.reserve(entries.size());
        // Walk newest to oldest and keep only the first (newest) occurrence of
        // each distinct entry, so repeated commands appear once in the box.
        std::unordered_set<std::string_view> seen;
        for (std::size_t offset = entries.size(); offset > 0; --offset) {
            std::size_t const index = offset - 1;
            if (!seen.insert(entries[index]).second) {
                continue;
            }
            auto const result = fuzzy_match(entries[index], history_query_);
            if (result.matched) {
                scored.emplace_back(result.score, index);
            }
        }
        std::sort(scored.begin(), scored.end(), [](auto const& lhs, auto const& rhs) {
            if (lhs.first != rhs.first) {
                return lhs.first > rhs.first;
            }
            return lhs.second > rhs.second;
        });
        history_matches_.reserve(scored.size());
        for (auto const& match : scored) {
            history_matches_.push_back(match.second);
        }
        history_cursor_ = std::clamp(history_cursor_, 0, std::max(0, static_cast<int>(history_matches_.size()) - 1));
    }

    void app::apply_history_match() {
        if (history_matches_.empty()) {
            overlay_ = overlay::none;
            return;
        }
        std::size_t const index = history_matches_[static_cast<std::size_t>(history_cursor_)];
        composer_.history_jump(index);
        dismiss_completions();
        overlay_ = overlay::none;
    }

    void app::on_update(acp::update const& update) {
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
            if (!update.text.empty()) {
                add_entry(entry_kind::output, update.text);
            }
            return;
        }
        if (update.kind == "agent_message_chunk") {
            if (update.text.empty()) {
                return;
            }
            if (!update.message_id.empty()) {
                auto const it = message_index_.find(update.message_id);
                if (it != message_index_.end() && it->second < transcript_.size()) {
                    transcript_[it->second].text += update.text;
                    return;
                }
                std::size_t const index = transcript_.size();
                add_entry(entry_kind::assistant, update.text, {}, {}, update.message_id);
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
                auto const it = thought_index_.find(update.message_id);
                if (it != thought_index_.end() && it->second < transcript_.size()) {
                    transcript_[it->second].text += update.text;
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

    void app::on_prompt_done(bool ok, std::string const& reason, std::string const& error) {
        busy_ = false;
        save_active_tab();
        persist_workspace();
        if (!ok) {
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
        if (log_.size() > 4000) {
            log_.erase(0, log_.size() - 4000);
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

    void app::preview_session(std::string const& id) {
        if (id == preview_id_ && preview_active_) {
            return;
        }
        preview_transcript_.clear();
        preview_id_     = id;
        preview_active_ = true;
        preview_title_.clear();
        preview_provider_.clear();

        std::string error;
        auto        session = state::load_session(id, error);
        if (!session) {
            entry item;
            item.kind = entry_kind::error;
            item.text = "Could not load session " + id;
            preview_transcript_.push_back(std::move(item));
            return;
        }
        preview_title_    = session->title;
        preview_provider_ = session->provider;
        load_session_entries(preview_transcript_, id, session->provider.empty());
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
        if (session_id_.empty()) {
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
        if (active_tab_ >= 0 && active_tab_ < static_cast<int>(tabs_.size())) {
            tabs_[static_cast<std::size_t>(active_tab_)].title = title;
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

    std::string app::tab_title(tab const& value) const {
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
            if (text.size() > 24) {
                text.resize(24);
                text += "…";
            }
            return text;
        }
        return value.session_id.empty() ? std::string("new") : value.session_id.substr(0, 12);
    }

    void app::load_session_entries(std::vector<entry>& out, std::string const& id, bool chain_mode) {
        std::string error;
        auto const  messages = state::session_messages(id, error);

        std::string last_user;
        std::string chain_context;
        for (auto const& message : messages) {
            auto const  data = nlohmann::json::parse(message.data, nullptr, false);
            std::string text = data.is_object() ? data.value("text", std::string{}) : std::string{};
            if (message.role == "user") {
                last_user = text;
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
            item.kind = kind == "output" ? entry_kind::output : entry_kind::assistant;
            item.text = std::move(text);
            out.push_back(std::move(item));
        }
    }

    void app::save_active_tab() {
        if (active_tab_ < 0 || active_tab_ >= static_cast<int>(tabs_.size())) {
            return;
        }
        tab& value       = tabs_[static_cast<std::size_t>(active_tab_)];
        value.session_id = session_id_;
        value.title      = session_title_;
        value.agent      = agent_;
        value.transcript = transcript_;
        value.scroll     = scroll_;
    }

    void app::activate_tab(int index) {
        if (busy_ || index < 0 || index >= static_cast<int>(tabs_.size()) || index == active_tab_) {
            return;
        }
        save_active_tab();
        active_tab_    = index;
        session_id_    = tabs_[static_cast<std::size_t>(index)].session_id;
        session_title_ = tabs_[static_cast<std::size_t>(index)].title;
        agent_         = tabs_[static_cast<std::size_t>(index)].agent;
        update_agent_index();
        transcript_ = tabs_[static_cast<std::size_t>(index)].transcript;
        scroll_     = tabs_[static_cast<std::size_t>(index)].scroll;
        message_index_.clear();
        thought_index_.clear();
        needs_resume_ = true;
        persist_workspace();
    }

    void app::open_tab(std::string const& id) {
        save_active_tab();

        tab value;
        value.session_id = id;
        value.agent      = agent_;
        std::string error;
        bool        chain_mode = true;
        if (auto stored = state::load_session(id, error)) {
            value.title = stored->title;
            chain_mode  = stored->provider.empty();
            if (!stored->agent.empty()) {
                value.agent = stored->agent;
            }
        }
        load_session_entries(value.transcript, id, chain_mode);

        tabs_.push_back(std::move(value));
        active_tab_    = static_cast<int>(tabs_.size()) - 1;
        session_id_    = id;
        session_title_ = tabs_.back().title;
        agent_         = tabs_.back().agent;
        update_agent_index();
        transcript_ = tabs_.back().transcript;
        scroll_     = 0;
        message_index_.clear();
        thought_index_.clear();
        needs_resume_ = true;
        persist_workspace();
    }

    void app::close_tab(int index) {
        if (busy_ || index < 0 || index >= static_cast<int>(tabs_.size())) {
            return;
        }
        if (index == active_tab_) {
            if (!session_id_.empty()) {
                std::string error;
                (void) client_->close_session(session_id_, error);
            }
        }
        tabs_.erase(tabs_.begin() + index);
        if (tabs_.empty()) {
            active_tab_ = -1;
            session_id_.clear();
            new_session();
            return;
        }
        if (active_tab_ > index) {
            --active_tab_;
        } else if (active_tab_ == index) {
            active_tab_ = std::min(index, static_cast<int>(tabs_.size()) - 1);
            session_id_ = tabs_[static_cast<std::size_t>(active_tab_)].session_id;
            agent_      = tabs_[static_cast<std::size_t>(active_tab_)].agent;
            update_agent_index();
            transcript_ = tabs_[static_cast<std::size_t>(active_tab_)].transcript;
            scroll_     = tabs_[static_cast<std::size_t>(active_tab_)].scroll;
            message_index_.clear();
            thought_index_.clear();
            needs_resume_ = true;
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
        for (auto const& id : record->open) {
            if (id.empty()) {
                continue;
            }
            tab value;
            value.session_id = id;
            bool chain_mode  = true;
            auto stored      = state::load_session(id, error);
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
            load_session_entries(value.transcript, id, chain_mode);
            tabs_.push_back(std::move(value));
        }
        if (tabs_.empty()) {
            return;
        }
        int active = 0;
        for (std::size_t i = 0; i < tabs_.size(); ++i) {
            if (tabs_[i].session_id == record->active) {
                active = static_cast<int>(i);
            }
        }
        active_tab_    = active;
        session_id_    = tabs_[static_cast<std::size_t>(active)].session_id;
        session_title_ = tabs_[static_cast<std::size_t>(active)].title;
        agent_         = tabs_[static_cast<std::size_t>(active)].agent;
        update_agent_index();
        transcript_   = tabs_[static_cast<std::size_t>(active)].transcript;
        scroll_       = tabs_[static_cast<std::size_t>(active)].scroll;
        needs_resume_ = true;
    }

    void app::refresh_agents() {
        auto const& advertised = client_->agents();
        if (!advertised.empty()) {
            agents_ = advertised;
        }
        update_agent_index();
    }

    void app::update_agent_index() {
        for (std::size_t index = 0; index < agents_.size(); ++index) {
            if (agents_[index].name == agent_) {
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
        return &agents_[static_cast<std::size_t>(index)];
    }

    color app::agent_color() const {
        if (auto const* selected = current_agent(); selected != nullptr) {
            return agent_color_for(selected->name);
        }
        return agent_color_for(agent_);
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
        if (active_tab_ >= 0 && active_tab_ < static_cast<int>(tabs_.size())) {
            tabs_[static_cast<std::size_t>(active_tab_)].agent = agent_;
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

    void app::cycle_agent() {
        if (agents_.empty()) {
            return;
        }
        int const next =
          (std::clamp(agent_index_, 0, static_cast<int>(agents_.size()) - 1) + 1) % static_cast<int>(agents_.size());
        select_agent(agents_[static_cast<std::size_t>(next)].name);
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
                char const x = line[0];
                char const y = line[1];
                if (x == '?' && y == '?') {
                    ++untracked;
                } else if (x == 'A' || y == 'A') {
                    ++added;
                } else if (x == 'D' || y == 'D') {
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
        FILE*             pipe   = ::popen(cmd.c_str(), "r");
        if (pipe == nullptr) {
            return;
        }
        char line[1024];
        while (std::fgets(line, sizeof(line), pipe) != nullptr) {
            auto const value = trim_view(line);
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
        auto const  id = client_->new_session(options_.cwd, error, agent_);
        if (!id) {
            add_entry(entry_kind::error, error);
            return;
        }
        save_active_tab();
        tab value;
        value.session_id = *id;
        value.agent      = agent_;
        tabs_.push_back(std::move(value));
        active_tab_ = static_cast<int>(tabs_.size()) - 1;
        session_id_ = *id;
        session_title_.clear();
        needs_resume_ = false;
        clear_transcript();
        scroll_ = 0;
        add_entry(entry_kind::info, "New session.");
        persist_workspace();
    }

    void app::load_session(std::string const& id) {
        if (busy_) {
            return;
        }
        dismiss_completions();
        for (std::size_t i = 0; i < tabs_.size(); ++i) {
            if (tabs_[i].session_id == id) {
                activate_tab(static_cast<int>(i));
                return;
            }
        }
        open_tab(id);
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
        auto const id = client_->new_session(options_.cwd, error, agent_);
        if (!id) {
            add_entry(entry_kind::error, error);
            return;
        }
        session_id_ = *id;
        model_      = model;
        tabs_.clear();
        tab value;
        value.session_id = *id;
        value.agent      = agent_;
        tabs_.push_back(std::move(value));
        active_tab_   = 0;
        needs_resume_ = false;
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
        std::sort(ranked.begin(), ranked.end(), [](auto const& lhs, auto const& rhs) {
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
        if (!model_.empty()) {
            styled_line line;
            style const dim = theme_.dim().with_bg(theme_.panel);
            line.append("  ", dim);
            // The agent badge is painted in the agent's own colour so the
            // active controller is obvious at a glance.
            line.append(agent_label(), style{agent_color(), theme_.panel, attr_bold});
            line.append("  /" + model_, dim);
            out.push_back(std::move(line));
        }

        tab_hits_.clear();
        tab_bar_y_ = -1;
        if (tabs_.size() <= 1) {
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
            tab const&  value = tabs_[i];
            std::string label = tab_title(value);
            if (static_cast<int>(i) == active_tab_) {
                // The active tab's snapshot may lag behind the live view.
                tab live        = value;
                live.transcript = transcript_;
                label           = tab_title(live);
            }
            label                = clip_to_width(label, label_cap);
            // " label × " — one leading space, the label, a space, the close
            // glyph and a trailing space.
            int const item_width = visible_width(label) + 4;
            items.push_back({static_cast<int>(i), std::move(label), item_width});
        }

        int const last_index = static_cast<int>(items.size()) - 1;
        int const active     = std::clamp(active_tab_, 0, last_index);
        tab_first_           = std::clamp(tab_first_, 0, last_index);

        // A window is feasible when its tabs, the `│` separators between them,
        // and the overflow arrows fit on one line. The separators must be
        // counted here: otherwise the painted strip overflows `width`, the
        // header text wraps, and the hit boxes no longer match the screen.
        auto const fits = [&](int first, int last) {
            int used = (first > 0 ? 2 : 0) + (last < last_index ? 2 : 0);
            for (int i = first; i <= last; ++i) {
                used += items[static_cast<std::size_t>(i)].width;
            }
            used += std::max(0, last - first);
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
            int const room = std::max(4, width - (first > 0 ? 2 : 0) - (first < last_index ? 2 : 0));
            items[static_cast<std::size_t>(first)].label =
              clip_to_width(items[static_cast<std::size_t>(first)].label, std::max(1, room - 4));
            items[static_cast<std::size_t>(first)].width =
              visible_width(items[static_cast<std::size_t>(first)].label) + 4;
        }
        tab_first_ = first;

        style const dim = theme_.dim().with_bg(theme_.panel);
        styled_line bar;
        int         x = 0;
        if (first > 0) {
            bar.append("‹ ", dim);
            x += 2;
        }
        for (int i = first; i <= last; ++i) {
            bool const        is_active = i == active_tab_;
            style const       st        = is_active ? theme_.accent_style().with_bg(theme_.panel) : dim;
            std::string const text      = " " + items[static_cast<std::size_t>(i)].label + " ";
            int const         begin     = x;
            bar.append(text, st);
            x                     += visible_width(text);
            int const close_begin  = x;
            bar.append("×", is_active ? theme_.base().with_fg(theme_.error).with_bg(theme_.panel) : dim);
            x                   += 1;
            int const close_end  = x;
            bar.append(" ", st);
            x += 1;
            tab_hits_.push_back({items[static_cast<std::size_t>(i)].index, begin, close_end, close_begin, close_end});
            if (i < last) {
                bar.append("│", dim);
                x += 1;
            }
        }
        if (last < last_index) {
            bar.append(" ›", dim);
        }
        out.push_back(std::move(bar));
        tab_bar_y_ = static_cast<int>(out.size()) - 1;
        return out;
    }

    std::vector<styled_line> app::status_lines() const {
        style const dim     = theme_.dim().with_bg(theme_.panel);
        style const surface = theme_.panel_style();
        style const bar     = theme_.accent_style().with_bg(theme_.panel);
        int const   inset   = 2;
        int const   width   = term_->width();
        int const   inner   = std::max(1, width - 1 - inset);

        std::string right;
        if (busy_) {
            static constexpr std::string_view frames = "|/-\\";
            right = std::string("working ") + frames.at(static_cast<std::size_t>(spinner_ % 4)) + "  ";
        } else if (!status_.empty()) {
            right = status_ + "  ";
        } else {
            right = "Ctrl+P commands · Ctrl+C cancel  ";
        }

        // The agent badge keeps its own colour in the status bar too, so the
        // active controller is visible even in chain mode (no model line).
        styled_line line;
        if (!agent_.empty()) {
            line.append(agent_label(), style{agent_color(), theme_.panel, attr_bold});
            line.append("  ·  ", dim);
        }
        std::string rest;
        if (!provider_.empty()) {
            rest = provider_;
            if (!model_.empty()) {
                rest += "/" + model_;
            }
            rest += "  ·  ";
        }
        rest += fs::short_path(options_.cwd, 40);
        if (git_.repo) {
            rest += "  ·  " + git_.branch;
            if (!git_.changes.empty()) {
                rest += " " + git_.changes;
            }
            if (!git_.subject.empty()) {
                rest += "  ·  " + git_.subject;
            }
        }
        line.append(rest, dim);

        int const available = std::max(0, inner - static_cast<int>(right.size()));
        if (line.width() > available) {
            // Drop the color rather than overflow the row; the badge is only
            // lost on a terminal too narrow to show the status at all.
            std::string plain;
            for (auto const& span : line.spans) {
                plain += span.text;
            }
            line = styled_line{};
            line.append(clip_to_width(plain, available), dim);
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

    std::vector<styled_line> app::composer_lines(int width) const {
        style const surface = theme_.surface_style();
        style const bar     = theme_.accent_style().with_bg(theme_.surface);
        int const   inset   = 2;
        int const   inner   = std::max(1, width - 1 - inset);

        std::vector<styled_line> content;
        if (composer_.empty()) {
            content.push_back(make_line(provider_.empty() ? "Write a prompt (.note, .ai.*, .reply)…" : "Ask anything…",
                                        theme_.dim().with_bg(theme_.surface)));
        } else {
            for (auto const& raw : split_newlines(composer_.text())) {
                content.push_back(make_line(raw, theme_.base().with_bg(theme_.surface)));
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
        (void) width;
        std::vector<styled_line> out;
        if (script_.empty()) {
            return out;
        }
        auto lines = split_newlines(script_);
        while (!lines.empty() && lines.back().empty()) {
            lines.pop_back();
        }
        std::size_t const max_lines = 3;
        std::size_t const start     = lines.size() > max_lines ? lines.size() - max_lines : 0;
        for (std::size_t index = start; index < lines.size(); ++index) {
            styled_line line;
            line.append(lines[index], theme_.dim().with_bg(theme_.panel));
            out.push_back(std::move(line));
        }
        return out;
    }

    std::vector<styled_line> app::transcript_lines(int width) const {
        std::vector<styled_line> out;
        int const                block_width = std::max(1, width);
        int const                inset       = 2;
        style const              surface     = theme_.surface_style();
        style const              bar         = theme_.accent_style().with_bg(theme_.surface);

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
        }

        entry_kind  previous_kind = entry_kind::info;
        bool        first_entry   = true;
        auto const& items         = preview_active_ ? preview_transcript_ : transcript_;
        for (auto const& item : items) {
            // A blank line starts each new turn (a user message) and separates a
            // reply from the message it answers, so agent output never looks like
            // part of the user's own block.
            bool const starts_turn  = item.kind == entry_kind::user;
            bool const answers_user = (item.kind == entry_kind::assistant || item.kind == entry_kind::output) &&
                                      previous_kind == entry_kind::user;
            if (!first_entry && (starts_turn || answers_user)) {
                out.emplace_back();
            }
            previous_kind          = item.kind;
            first_entry            = false;
            std::string const text = rstrip_newlines(item.text);
            switch (item.kind) {
                case entry_kind::user: {
                    style const user_style           = theme_.base().with_fg(theme_.user).with_bg(theme_.surface);
                    // A chain command is a script and must stay verbatim; a bare
                    // message is prose, so format its inline Markdown.
                    std::string_view const trimmed   = trim_view(text);
                    bool const             is_script = chain_mode && !trimmed.empty() && trimmed.front() == '.';
                    if (is_script) {
                        std::vector<styled_line> content;
                        for (auto const& raw : split_newlines(text)) {
                            content.push_back(make_line(raw, user_style));
                        }
                        push_block(out, std::move(content), block_width, surface, bar, inset);
                    } else {
                        int const            inner = std::max(1, block_width - inset - 1);
                        markdown_theme const md    = make_markdown_theme(theme_, user_style);
                        auto                 lines = render_inline(text, inner, md, user_style);
                        push_block(out, std::move(lines), block_width, surface, bar, inset, /*wrap_content=*/false);
                    }
                    break;
                }
                case entry_kind::assistant: {
                    int const            inner = std::max(1, block_width - inset - 1);
                    markdown_theme const md    = make_markdown_theme(theme_, theme_.base());
                    auto                 lines = render_markdown(text, inner, md);
                    // Only user input is boxed; a reply is plain indented text.
                    push_inset(out, std::move(lines), block_width, theme_.base(), inset, /*wrap_content=*/false);
                    break;
                }
                case entry_kind::output: {
                    int const            inner = std::max(1, block_width - inset - 1);
                    markdown_theme const md    = make_markdown_theme(theme_, theme_.base());
                    auto                 lines = render_output(text, inner, md, theme_);
                    push_inset(out, std::move(lines), block_width, theme_.base(), inset, /*wrap_content=*/false);
                    break;
                }
                case entry_kind::thought: {
                    std::vector<styled_line> content;
                    for (auto const& raw : split_newlines(text)) {
                        content.push_back(make_line(raw, theme_.dim().with_attrs(attr_italic)));
                    }
                    push_inset(out, std::move(content), block_width, theme_.base(), inset);
                    break;
                }
                case entry_kind::tool: {
                    styled_line line;
                    line.append("⚙ ", theme_.base().with_fg(theme_.tool));
                    line.append(item.title.empty() ? std::string("tool") : item.title,
                                theme_.base().with_fg(theme_.tool).with_attrs(attr_bold));
                    if (!item.status.empty()) {
                        line.append("  [" + item.status + "]", theme_.dim());
                    }
                    push_inset(out, {std::move(line)}, block_width, theme_.base(), inset);
                    if (item.expanded && !item.detail.empty()) {
                        std::vector<styled_line> detail;
                        for (auto const& raw : split_newlines(item.detail)) {
                            detail.push_back(make_line(raw, theme_.dim()));
                        }
                        push_inset(out, std::move(detail), block_width, theme_.base(), inset + 2);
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

    void app::begin_selection(int x, int y) {
        selecting_          = true;
        has_selection_      = true;
        selection_anchor_x_ = x;
        selection_anchor_y_ = y;
        selection_focus_x_  = x;
        selection_focus_y_  = y;
    }

    void app::update_selection(int x, int y) {
        if (!selecting_) {
            return;
        }
        selection_focus_x_ = x;
        selection_focus_y_ = y;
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
            for (auto const& span : last_transcript_[index].spans) {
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

        int x1 = selection_anchor_x_;
        int y1 = selection_anchor_y_;
        int x2 = selection_focus_x_;
        int y2 = selection_focus_y_;
        if (y1 > y2 || (y1 == y2 && x1 > x2)) {
            std::swap(x1, x2);
            std::swap(y1, y2);
        }

        int const body_begin = last_body_top_;
        int const body_end   = last_body_top_ + last_body_height_ - 1;
        y1                   = std::clamp(y1, body_begin, body_end);
        y2                   = std::clamp(y2, body_begin, body_end);

        auto const& lines = last_transcript_;
        std::string out;
        for (int y = y1; y <= y2; ++y) {
            int const index = last_transcript_start_ + (y - last_body_top_);
            if (index < 0 || index >= static_cast<int>(lines.size())) {
                continue;
            }
            std::string text;
            for (auto const& span : lines[static_cast<std::size_t>(index)].spans) {
                text += span.text;
            }

            // Every transcript row starts with a three-cell gutter (the accent
            // bar plus its inset, or plain spaces), so a selection that starts
            // at the left edge copies the content without the decoration.
            int const   start_column = std::max(y == y1 ? x1 : 0, 3);
            int const   end_column   = y == y2 ? x2 + 1 : std::max(start_column, term_->width());
            std::string piece        = slice_columns(text, start_column, end_column);
            while (!piece.empty() && (piece.back() == ' ' || piece.back() == '\t')) {
                piece.pop_back();
            }
            out += piece;
            if (y != y2) {
                out += '\n';
            }
        }
        return out;
    }

    void app::paint_selection(screen& target) {
        if (!has_selection_ || last_body_height_ <= 0) {
            return;
        }

        int x1 = selection_anchor_x_;
        int y1 = selection_anchor_y_;
        int x2 = selection_focus_x_;
        int y2 = selection_focus_y_;
        if (y1 > y2 || (y1 == y2 && x1 > x2)) {
            std::swap(x1, x2);
            std::swap(y1, y2);
        }

        int const body_begin = last_body_top_;
        int const body_end   = last_body_top_ + last_body_height_ - 1;
        y1                   = std::clamp(y1, body_begin, body_end);
        y2                   = std::clamp(y2, body_begin, body_end);

        for (int y = y1; y <= y2; ++y) {
            int const begin = y == y1 ? x1 : 0;
            int const end   = y == y2 ? x2 : target.width() - 1;
            for (int x = std::max(0, begin); x <= end && x < target.width(); ++x) {
                target.at(x, y).st.attrs |= attr_reverse;
            }
        }
    }

    std::vector<std::pair<std::string, bool>> app::context_items() const {
        return {
          { "Copy selection",            has_selection_},
          {       "Copy all", !last_transcript_.empty()},
          {"Clear selection",            has_selection_},
        };
    }

    void app::open_context_menu(int x, int y) {
        // A right-click ends any in-progress drag but keeps its highlight.
        selecting_       = false;
        overlay_         = overlay::context_menu;
        context_x_       = x;
        context_y_       = y;
        auto const items = context_items();
        overlay_index_   = 0;
        while (
          overlay_index_ < static_cast<int>(items.size()) && !items[static_cast<std::size_t>(overlay_index_)].second)
        {
            ++overlay_index_;
        }
        if (overlay_index_ >= static_cast<int>(items.size())) {
            overlay_index_ = 0;
        }
    }

    void app::activate_context_item() {
        auto const items = context_items();
        if (overlay_index_ < 0 || overlay_index_ >= static_cast<int>(items.size())) {
            return;
        }
        if (!items[static_cast<std::size_t>(overlay_index_)].second) {
            return;
        }
        switch (overlay_index_) {
            case 0: copy_selection(); break;
            case 1: copy_all(); break;
            case 2: clear_selection(); break;
            default: break;
        }
        overlay_ = overlay::none;
    }

    void app::build_context(screen& target, int width, int height) {
        auto const items = context_items();
        int const  w     = std::min(24, std::max(1, width));
        int const  h     = static_cast<int>(items.size()) + 2;

        int x = std::clamp(context_x_, 0, std::max(0, width - w));
        int y = context_y_;
        if (y + h > height) {
            y = context_y_ - h;
        }
        y = std::clamp(y, 0, std::max(0, height - h));

        // Remember the painted rectangle so a click can be mapped to its rows.
        context_x_ = x;
        context_y_ = y;
        context_w_ = w;
        context_h_ = h;

        int const                content_w = std::max(1, w - 2);
        std::vector<styled_line> lines;
        for (std::size_t index = 0; index < items.size(); ++index) {
            style st = theme_.panel_style();
            if (!items[index].second) {
                st = theme_.dim().with_bg(theme_.panel);
            } else if (static_cast<int>(index) == overlay_index_) {
                st = theme_.base().with_bg(theme_.selection);
            }

            std::string label = " " + items[index].first;
            int const   used  = visible_width(label);
            if (used < content_w) {
                label.append(static_cast<std::size_t>(content_w - used), ' ');
            }
            styled_line line;
            line.append(label, st);
            lines.push_back(std::move(line));
        }

        element content = text(std::move(lines), 0, 1);
        element panel   = box(direction::vertical, {std::move(content)}, 0, 1);
        panel.border    = true;
        panel.title     = "Selection";
        panel.st        = theme_.panel_style();
        layout(panel, rect{x, y, w, h});
        paint(panel, target);
    }

    void app::build_history(screen& target, int width, int height) {
        int const panel_w   = std::min(70, std::max(1, width - 4));
        int const content_w = std::max(1, panel_w - 4);

        styled_line query;
        query.append("> ", theme_.accent_style().with_bg(theme_.panel));
        query.append(history_query_.empty() ? "search history" : history_query_,
                     history_query_.empty() ? theme_.dim().with_bg(theme_.panel) : theme_.base().with_bg(theme_.panel));

        auto const&              entries = composer_.history();
        std::vector<std::string> labels;
        labels.reserve(history_matches_.size());
        for (std::size_t const index : history_matches_) {
            labels.push_back(history_label(entries[index]));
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
                std::string label = clip_to_width(labels[static_cast<std::size_t>(offset + row)], content_w);
                int const   used  = visible_width(label);
                if (used < content_w) {
                    label.append(static_cast<std::size_t>(content_w - used), ' ');
                }
                style const st =
                  offset + row == history_cursor_ ? theme_.base().with_bg(theme_.selection) : theme_.panel_style();
                styled_line line;
                line.append(label, st);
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
        int const x       = (width - panel_w) / 2;
        int const y       = (height - panel_h) / 2;
        layout(panel, rect{x, y, panel_w, panel_h});
        paint(panel, target);
    }

    void app::render(screen& target, int& cursor_x, int& cursor_y, bool& cursor_visible) {
        int const width  = target.width();
        int const height = target.height();
        if (width <= 0 || height <= 0) {
            cursor_visible = false;
            return;
        }

        spinner_ = (spinner_ + 1) % 4;

        // Refresh the git badge at most every ~4 seconds (the loop renders at
        // ~30 fps) so libgit2 never runs on every frame.
        if (git_refresh_in_ <= 0) {
            refresh_git();
            git_refresh_in_ = 120;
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
        int const script_h       = static_cast<int>(script_lines(width).size());
        int const body_h         = std::max(0, height - header_h - status_h - script_h - composer_h);

        element header = text(std::move(header_view), header_h, 0);
        header.wrap    = false;
        header.st      = theme_.panel_style();

        auto transcript = transcript_lines(width);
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

        element script     = text(script_lines(width - 4), script_h, 0);
        element script_box = box(direction::vertical, {std::move(script)}, script_h, 0);
        script_box.pad_x   = 2;
        script_box.st      = theme_.panel_style();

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
        children.push_back(std::move(composer));
        children.push_back(std::move(status));

        element root = box(direction::vertical, std::move(children), height, 1);
        root.st      = theme_.base();
        layout(root, rect{0, 0, width, height});
        paint(root, target);
        paint_selection(target);

        // The composer is painted as a chat block: the accent bar is column 0,
        // the inset is two cells, so its text starts at column 3 and is
        // `width - 3` cells wide. The cursor must use the same origin and wrap
        // width as the painted text, otherwise it trails the insertion point.
        int const composer_y = header_h + body_h + script_h;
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
            case overlay::sessions: build_sessions(target, width, height); return;
            case overlay::models: build_models(target, width, height); return;
            case overlay::rename: build_rename(target, width, height); return;
            case overlay::context_menu: build_context(target, width, height); return;
            case overlay::history: build_history(target, width, height); return;
            case overlay::none: return;
        }
    }

    namespace {

        rect centered(int width, int height, int panel_width, int panel_height) {
            int const w = std::min(panel_width, std::max(1, width - 4));
            int const h = std::min(panel_height, std::max(1, height - 4));
            return rect{(width - w) / 2, (height - h) / 2, w, h};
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
                std::string label   = clip_to_width(items[index].first, label_col);
                int const   label_w = visible_width(label);
                int const   gap     = std::max(2, label_col - label_w + 2);
                int const   room    = std::max(0, width - 1 - label_w - gap);
                std::string hint    = clip_to_width(items[index].second, room);

                std::string line;
                line += ' ';
                line += label;
                line.append(static_cast<std::size_t>(gap), ' ');
                line           += hint;
                int const used  = visible_width(line);
                if (used < width) {
                    line.append(static_cast<std::size_t>(width - used), ' ');
                }

                style const st = static_cast<int>(index) == selected ? highlight : base;
                styled_line out;
                out.append(line, st);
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
            auto const& item = completions_[static_cast<std::size_t>(offset + i)];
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

        int y = composer_y - panel_h;
        if (y < 1) {
            y = std::min(composer_y + 1, std::max(0, height - panel_h));
        }
        layout(panel, rect{1, y, panel_w, panel_h});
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
          {text({query}, 1, 0),
           text(list_lines(rows,
                           palette_index_,
                           theme_.panel_style(),
                           theme_.base().with_bg(theme_.selection),
                           panel_w - 4),
                0,
                1)},
          0,
          1);
        content.pad_x = 1;
        content.pad_y = 1;

        element panel = box(direction::vertical, {std::move(content)}, 0, 1);
        panel.border  = true;
        panel.title   = "Commands";
        panel.st      = theme_.panel_style();
        layout(panel, centered(width, height, panel_w, 18));
        paint(panel, target);
    }

    void app::build_help(screen& target, int width, int height) {
        std::vector<std::pair<std::string, std::string>> rows{
          {               "Ctrl+P",            "command palette"},
          {               "Ctrl+R",             "search history"},
          {               "Ctrl+N",                "new session"},
          {               "Ctrl+O",                   "sessions"},
          {               "Ctrl+M",               "model picker"},
          {            "Shift+Tab",               "switch agent"},
          {               "Ctrl+L",           "clear transcript"},
          {             "Ctrl+C/D",              "cancel / quit"},
          {"Enter/Alt/Shift+Enter",             "send / newline"},
          {               "Ctrl+J",           "newline fallback"},
          {                  "Tab",          "accept completion"},
          {                "/ @ .", "complete command/file/tool"},
          {            "PgUp/PgDn",          "scroll transcript"},
          {        "Ctrl+Home/End",               "top / bottom"},
          {                 "Drag",         "select + copy text"},
          {                 "Edge",           "drag auto-scroll"},
          {          "Right-click",             "selection menu"},
          {                  "Esc",              "close overlay"},
        };

        element content =
          box(direction::vertical,
              {text(list_lines(rows, -1, theme_.panel_style(), theme_.panel_style(), 40), 0, 1)},
              0,
              1);
        content.pad_x = 1;
        content.pad_y = 1;

        element panel = box(direction::vertical, {std::move(content)}, 0, 1);
        panel.border  = true;
        panel.title   = "Keys";
        panel.st      = theme_.panel_style();
        layout(panel, centered(width, height, 52, 20));
        paint(panel, target);
    }

    void app::build_permission(screen& target, int width, int height) {
        std::vector<std::pair<std::string, std::string>> rows;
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
            if (input.size() > 200) {
                input = input.substr(0, 200) + "…";
            }
            header.push_back(make_line(input, theme_.code_style()));
        }

        element content = box(
          direction::vertical,
          {text(header, 0, 0),
           text(list_lines(rows, overlay_index_, theme_.panel_style(), theme_.base().with_bg(theme_.selection), 50),
                0,
                1)},
          0,
          1);
        content.pad_x = 1;
        content.pad_y = 1;

        element panel = box(direction::vertical, {std::move(content)}, 0, 1);
        panel.border  = true;
        panel.title   = "Permission";
        panel.st      = theme_.panel_style();
        layout(panel, centered(width, height, 60, 18));
        paint(panel, target);
    }

    void app::build_sessions(screen& target, int width, int height) {
        std::vector<std::pair<std::string, std::string>> rows;
        rows.reserve(sessions_.size());
        for (auto const& item : sessions_) {
            std::string title = item.title;
            if (title.empty()) {
                title = item.id.empty() ? std::string("(untitled)") : item.id.substr(0, 12);
            }
            std::string hint = relative_time(item.updated);
            if (!item.cwd.empty()) {
                hint += " · " + fs::short_path(item.cwd, 28);
            }
            rows.emplace_back(std::move(title), std::move(hint));
        }
        if (rows.empty()) {
            rows.emplace_back("(no saved sessions)", "");
        }

        element content = box(
          direction::vertical,
          {text(list_lines(rows, overlay_index_, theme_.panel_style(), theme_.base().with_bg(theme_.selection), 64),
                0,
                1),
           text({make_line("Enter load · r rename · n new · Esc close", theme_.dim().with_bg(theme_.panel))}, 1, 0)},
          0,
          1);
        content.pad_x = 1;
        content.pad_y = 1;

        element panel = box(direction::vertical, {std::move(content)}, 0, 1);
        panel.border  = true;
        panel.title   = "Sessions";
        panel.st      = theme_.panel_style();
        layout(panel, centered(width, height, 72, 20));
        paint(panel, target);
    }

    void app::build_rename(screen& target, int width, int height) {
        std::string shown = rename_.text();
        if (shown.empty()) {
            shown = "(untitled)";
        }
        shown = clip_to_width(shown, 64);

        element content =
          box(direction::vertical,
              {text({make_line("Session title", theme_.dim().with_bg(theme_.panel))}, 1, 0),
               text({make_line(shown, theme_.base().with_bg(theme_.panel))}, 1, 0),
               text({make_line("Enter save · Esc cancel", theme_.dim().with_bg(theme_.panel))}, 1, 0)},
              0,
              1);
        content.pad_x = 1;
        content.pad_y = 1;

        element panel = box(direction::vertical, {std::move(content)}, 0, 1);
        panel.border  = true;
        panel.title   = "Rename session";
        panel.st      = theme_.panel_style();
        layout(panel, centered(width, height, 72, 7));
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
          {text(list_lines(rows, overlay_index_, theme_.panel_style(), theme_.base().with_bg(theme_.selection), 64),
                0,
                1),
           text({make_line("Enter select · Esc close", theme_.dim().with_bg(theme_.panel))}, 1, 0)},
          0,
          1);
        content.pad_x = 1;
        content.pad_y = 1;

        element panel = box(direction::vertical, {std::move(content)}, 0, 1);
        panel.border  = true;
        panel.title   = "Model — " + provider_;
        panel.st      = theme_.panel_style();
        layout(panel, centered(width, height, 72, 20));
        paint(panel, target);
    }

} // namespace dana::tui
