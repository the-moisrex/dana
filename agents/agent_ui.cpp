#include "agent_ui.hpp"

#include "../ai/cli.hpp"
#include "../ai/render.hpp"
#include "../core/config.hpp"
#include "../core/env.hpp"
#include "../core/strings.hpp"
#include "../runtime/basic_context.hpp"
#include "../runtime/tool_call.hpp"
#include "../runtime/tool_exec.hpp"

#include <algorithm>
#include <string>
#include <string_view>
#include <unistd.h>

namespace dana::agents {

    namespace {

        constexpr std::string_view kDim   = "\x1b[2m";
        constexpr std::string_view kReset = "\x1b[0m";

        using dana::text::lstrip_view;

        // A Markdown code fence (``` or ~~~), possibly indented.
        bool is_fence(std::string_view line) {
            std::string_view const trimmed = lstrip_view(line);
            if (trimmed.size() < 3) {
                return false;
            }
            char const marker = trimmed.front();
            if (marker != '`' && marker != '~') {
                return false;
            }
            return trimmed.substr(0, 3) == std::string(3, marker);
        }

        // The model's prose, with the blocks that carry tool calls removed. A bare
        // JSON document (the whole answer is one call) has no prose.
        std::string prose_of(std::string_view answer) {
            auto const calls = tool_call::extract(answer);
            if (calls.empty()) {
                return std::string(answer);
            }
            std::string out;
            std::size_t pos = 0;
            while (pos < answer.size()) {
                auto const             newline  = answer.find('\n', pos);
                auto const             line_end = newline == std::string_view::npos ? answer.size() : newline;
                std::string_view const line     = answer.substr(pos, line_end - pos);
                if (!is_fence(line)) {
                    out.append(line);
                    out += '\n';
                    pos  = newline == std::string_view::npos ? answer.size() : newline + 1;
                    continue;
                }
                char const        marker      = lstrip_view(line).front();
                std::size_t       cursor      = newline == std::string_view::npos ? answer.size() : newline + 1;
                std::size_t const body_start  = cursor;
                std::size_t       close_start = answer.size();
                std::size_t       close_end   = answer.size();
                while (cursor < answer.size()) {
                    auto const             inner_end  = answer.find('\n', cursor);
                    auto const             inner_stop = inner_end == std::string_view::npos ? answer.size() : inner_end;
                    std::string_view const inner      = answer.substr(cursor, inner_stop - cursor);
                    if (is_fence(inner) && lstrip_view(inner).front() == marker) {
                        close_start = cursor;
                        close_end   = inner_end == std::string_view::npos ? answer.size() : inner_end + 1;
                        break;
                    }
                    cursor = inner_end == std::string_view::npos ? answer.size() : inner_end + 1;
                }
                std::string_view const body = answer.substr(body_start, close_start - body_start);
                if (tool_call::extract(body).empty()) {
                    out.append(answer.substr(pos, close_end - pos));
                }
                pos = close_end;
            }
            std::string_view const trimmed = lstrip_view(answer);
            if (!trimmed.empty() && (trimmed.front() == '{' || trimmed.front() == '[' || trimmed.front() == '<')) {
                return {};
            }
            for (auto const& call : calls) {
                if (call.block.empty()) {
                    continue;
                }
                for (std::size_t at = out.find(call.block); at != std::string::npos; at = out.find(call.block, at)) {
                    out.erase(at, call.block.size());
                }
            }
            return out;
        }

        void write_prose(std::string_view prose, bool no_color, bool raw) {
            if (text::strip_newlines(prose).empty()) {
                return;
            }
            ai::render_options options;
            options.color         = !no_color;
            options.raw           = raw;
            options.show_thinking = false;
            ai::renderer view(
              options,
              [](std::string_view chunk) {
                  context.emit(out_event{chunk});
              },
              [](std::string_view chunk) {
                  context.emit(err_event{chunk});
              });
            view.handle(ai::text(prose));
            view.finish();
        }

        std::size_t line_count(std::string_view text) {
            std::size_t count = 1;
            for (char const byte : text) {
                if (byte == '\n') {
                    ++count;
                }
            }
            return count;
        }

        void write_tool_results(tool_batch_result const& outcome, std::size_t preview_lines, bool full, bool color) {
            for (auto const& call : outcome.results) {
                if (!call.ok) {
                    context.emit(
                      err_event{dimmed("    (failed, exit " + std::to_string(call.exit_code) + ")\n", color)});
                }

                std::string_view body = call.output;
                while (!body.empty() && (body.back() == '\n' || body.back() == '\r')) {
                    body.remove_suffix(1);
                }
                if (body.empty()) {
                    continue;
                }
                std::size_t const total    = line_count(body);
                std::size_t const shown    = full ? total : std::min(total, preview_lines);
                std::size_t       position = 0;
                for (std::size_t index = 0; index < shown && position < body.size(); ++index) {
                    auto const        newline = body.find('\n', position);
                    auto const        end     = newline == std::string_view::npos ? body.size() : newline;
                    std::string const line    = "    " + std::string(body.substr(position, end - position)) + "\n";
                    context.emit(err_event{dimmed(line, color)});
                    position = newline == std::string_view::npos ? body.size() : newline + 1;
                }
                if (shown < total) {
                    std::string const note =
                      "    … " + std::to_string(total - shown) + " more lines (--show-tools for the full result)\n";
                    context.emit(err_event{dimmed(note, color)});
                }
            }
        }

    } // namespace

    bool stderr_wants_color(bool const no_color) {
        return !no_color && !env::exists("NO_COLOR") && ::isatty(STDERR_FILENO) != 0;
    }

    std::string dimmed(std::string_view const text, bool const color) {
        if (!color) {
            return std::string(text);
        }
        std::string out(kDim);
        out += text;
        out += kReset;
        return out;
    }

    void agent_ui::status(std::string_view const text) const {
        if (ctx != nullptr) {
            dynamic_scope const scope{*ctx};
            context.emit(err_event{dimmed(text, color)});
        }
    }

    void agent_ui::usage(std::string_view /*text*/) {
        flush_usage();
    }

    void agent_ui::handle_stderr(std::string_view const chunk) {
        if (chunk.contains("[usage]")) {
            pending_usage.append(chunk);
            return;
        }
        if (ctx != nullptr) {
            dynamic_scope const scope{*ctx};
            context.emit(err_event{chunk});
        }
    }

    void agent_ui::flush_usage() {
        if (!pending_usage.empty() && ctx != nullptr) {
            dynamic_scope const scope{*ctx};
            context.emit(err_event{pending_usage});
            pending_usage.clear();
        }
    }

    void agent_ui::prose(std::string_view const answer) const {
        if (json || ctx == nullptr) {
            return;
        }
        dynamic_scope const scope{*ctx};
        write_prose(prose_of(answer), no_color, raw);
    }

    void agent_ui::results(tool_batch_result const& outcome, std::size_t const preview_lines, bool const full) {
        flush_usage();
        if (!no_tools && ctx != nullptr) {
            dynamic_scope const scope{*ctx};
            write_tool_results(outcome, preview_lines, full, color);
        }
    }

    void agent_ui::tool_start(tool_call::call const& call) const {
        if (no_tools) {
            return;
        }
        if (ctx != nullptr) {
            dynamic_scope const scope{*ctx};
            bool const          include_description = load_config(ctx->env().git_root).cli_description;
            context.emit(err_event{dimmed("  ⚙ " + tool_call::describe(call, include_description) + "\n", color)});
            if (chain_scope const* const chain = ctx->scope()) {
                std::string title;
                try {
                    title = tool_call::describe(call, include_description);
                } catch (std::exception const&) {
                    title = call.name;
                }
                chain->emit_progress(tool_start_event{
                  .call_id = call.id,
                  .name    = call.name,
                  .title   = std::move(title),
                  .input   = call.input,
                });
            }
        }
    }

    void agent_ui::turn_start(int const number, int const max_turns) const {
        std::string label = "· turn " + std::to_string(number);
        if (max_turns != 0) {
            label += "/" + std::to_string(max_turns);
        }
        status(label + "\n");
    }

    agent_ui make_agent_ui(bool const no_color, bool const json, bool const raw, bool const no_tools) {
        agent_ui ui;
        ui.ctx      = context.ptr();
        ui.no_color = no_color;
        ui.json     = json;
        ui.raw      = raw;
        ui.no_tools = no_tools;
        ui.color    = stderr_wants_color(no_color);
        return ui;
    }

} // namespace dana::agents
