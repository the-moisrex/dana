#include "../acp/session.hpp"

#include "../core/state.hpp"
#include "../core/strings.hpp"
#include "../runtime/basic_context.hpp"
#include "../runtime/chain_session.hpp"
#include "../runtime/errors.hpp"
#include "../runtime/terminal.hpp"
#include "../runtime/title.hpp"
#include "../runtime/tool_descriptor.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <format>
#include <nlohmann/json.hpp>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace dana {

    namespace {

        using nlohmann::json;

        std::size_t parse_count(std::string_view value, std::string_view tool, std::string_view flag) {
            try {
                std::size_t       parsed = 0;
                std::size_t       used   = 0;
                std::string const text(value);
                parsed = static_cast<std::size_t>(std::stoull(text, &used));
                if (used != text.size()) {
                    throw std::invalid_argument("trailing");
                }
                return parsed;
            } catch (...) {
                throw usage_error{std::format("prompt .{}: {} needs a number\n", tool, flag)};
            }
        }

        std::string first_line(std::string_view text, std::size_t limit = 72) {
            auto const newline = text.find('\n');
            if (newline != std::string_view::npos) {
                text = text.substr(0, newline);
            }
            text = text::trim_view(text);
            if (text.size() > limit) {
                text = text.substr(0, limit);
                text = text.substr(0, text.size());
                return std::string(text) + "…";
            }
            return std::string(text);
        }

        // Resolve the SESSION argument: an explicit id wins, then the ACP
        // session this chain is running inside, then the terminal/cwd chain
        // state `.reply` continues from.
        std::string resolve_session_id(std::string const& explicit_id, std::string_view tool) {
            if (!explicit_id.empty()) {
                return explicit_id;
            }
            if (chain_scope const* const scope = context.scope(); scope != nullptr && !scope->session_id.empty()) {
                return scope->session_id;
            }
            if (auto const stored = chain_session::load(terminal::current(), context.env().working_dir)) {
                if (!stored->session_id.empty()) {
                    return stored->session_id;
                }
            }
            throw usage_error{std::format("prompt .{}: no current session; pass SESSION\n", tool)};
        }

        std::string format_time(std::int64_t seconds) {
            if (seconds <= 0) {
                return "-";
            }
            auto const time = static_cast<std::time_t>(seconds);
            std::tm    local{};
            localtime_r(&time, &local);
            char buffer[32]{};
            (void) std::strftime(buffer, sizeof(buffer), "%Y-%m-%d %H:%M", &local);
            return buffer;
        }

        // ---- `.session.list` ------------------------------------------------

        struct list_options {
            std::size_t limit = 20;
            bool        json  = false;
            bool        here  = false;
            bool        all   = false;
        };

        list_options parse_list_options() {
            list_options opts;
            for (std::size_t i = 0; i < context.args().size(); ++i) {
                std::string_view const arg = context.args()[i];
                if (arg == "--json") {
                    opts.json = true;
                    continue;
                }
                if (arg == "--here") {
                    opts.here = true;
                    continue;
                }
                if (arg == "--all") {
                    opts.all = true;
                    continue;
                }
                if (arg == "--limit") {
                    if (i + 1 >= context.args().size()) {
                        throw usage_error{"prompt .session.list: --limit needs a value\n"};
                    }
                    opts.limit = parse_count(context.args()[++i], "session.list", "--limit");
                    continue;
                }
                throw usage_error{std::format("prompt .session.list: unknown option: {}\n", arg)};
            }
            return opts;
        }

        node_task execute_session_list() {
            list_options const    opts = parse_list_options();
            state::session_filter filter;
            filter.kind = opts.all ? std::string{} : std::string{"tui"};
            if (opts.here) {
                filter.directory = context.env().working_dir.string();
            }
            filter.limit = opts.limit;

            std::string error;
            auto const  sessions = state::list_sessions(filter, error);
            if (!error.empty()) {
                throw soft_error{error + "\n"};
            }

            if (opts.json) {
                json array = json::array();
                for (auto const& item : sessions) {
                    array.push_back(json{
                      {       "id",           item.id},
                      {    "title",        item.title},
                      {     "kind",         item.kind},
                      {"directory",    item.directory},
                      { "provider",     item.provider},
                      {    "model",        item.model},
                      {  "updated", item.time_updated},
                    });
                }
                context.out() += array.dump(2);
                context.out() += '\n';
                co_return;
            }

            std::string out;
            for (auto const& item : sessions) {
                out += std::format(
                  "{}  {}  {}  {}\n",
                  item.id,
                  format_time(item.time_updated),
                  item.kind.empty() ? "-" : item.kind,
                  item.title.empty() ? "(untitled)" : item.title);
            }
            if (out.empty()) {
                out = "no saved sessions\n";
            }
            context.out() += out;
            co_return;
        }

        // ---- `.session.show` ------------------------------------------------

        struct show_options {
            std::string id;
            bool        json = false;
        };

        show_options parse_show_options() {
            show_options opts;
            for (std::size_t i = 0; i < context.args().size(); ++i) {
                std::string_view const arg = context.args()[i];
                if (arg == "--json") {
                    opts.json = true;
                    continue;
                }
                if (arg.starts_with('-')) {
                    throw usage_error{std::format("prompt .session.show: unknown option: {}\n", arg)};
                }
                if (!opts.id.empty()) {
                    throw usage_error{"prompt .session.show: expected one session id\n"};
                }
                opts.id = std::string(arg);
            }
            return opts;
        }

        node_task execute_session_show() {
            show_options const opts = parse_show_options();
            std::string const  id   = resolve_session_id(opts.id, "session.show");
            std::string        error;
            auto               record = acp::load(id, error);
            if (!record) {
                throw soft_error{error.empty() ? "session not found: " + id + "\n" : error + "\n"};
            }

            if (opts.json) {
                json turns = json::array();
                if (record->turns.is_array()) {
                    for (std::size_t i = 0; i < record->turns.size(); ++i) {
                        auto const& mark = record->turns.at(i);
                        turns.push_back(json{
                          {"index", i + 1},
                          {"id", mark.value("id", std::string{})},
                          {"text", mark.value("text", std::string{})},
                          {"ts", mark.value("ts", std::int64_t{0})},
                        });
                    }
                }
                json out{
                  {             "id",              record->id},
                  {          "title",           record->title},
                  {       "provider",        record->provider},
                  {          "model",           record->model},
                  {          "turns",                   turns},
                  {"fork_session_id", record->fork_session_id},
                  {  "fork_boundary",   record->fork_boundary},
                };
                context.out() += out.dump(2);
                context.out() += '\n';
                co_return;
            }

            std::string out = std::format("{}  {}\n", record->id, record->title.empty() ? "(untitled)" : record->title);
            if (!record->fork_session_id.empty()) {
                out += std::format("fork of {} at {}\n", record->fork_session_id, record->fork_boundary);
            }
            std::size_t const count = acp::turn_boundary_count(*record);
            if (count == 0) {
                out += "no turns\n";
            }
            for (std::size_t i = 0; i < count; ++i) {
                auto const& mark  = record->turns.at(i);
                out              += std::format("{:>3}. {}\n", i + 1, first_line(mark.value("text", std::string{})));
            }
            context.out() += out;
            co_return;
        }

        // ---- `.session.fork` ------------------------------------------------

        struct fork_options {
            std::string                id;
            std::optional<std::size_t> at;
            std::string                title;
            bool                       json = false;
        };

        fork_options parse_fork_options() {
            fork_options opts;
            for (std::size_t i = 0; i < context.args().size(); ++i) {
                std::string_view const arg = context.args()[i];
                if (arg == "--json") {
                    opts.json = true;
                    continue;
                }
                if (arg == "--at" || arg == "--title") {
                    if (i + 1 >= context.args().size()) {
                        throw usage_error{std::format("prompt .session.fork: {} needs a value\n", arg)};
                    }
                    std::string_view const value = context.args()[++i];
                    if (arg == "--at") {
                        opts.at = parse_count(value, "session.fork", "--at");
                    } else {
                        opts.title = std::string(value);
                    }
                    continue;
                }
                if (arg.starts_with('-')) {
                    throw usage_error{std::format("prompt .session.fork: unknown option: {}\n", arg)};
                }
                if (!opts.id.empty()) {
                    throw usage_error{"prompt .session.fork: expected one session id\n"};
                }
                opts.id = std::string(arg);
            }
            return opts;
        }

        node_task execute_session_fork() {
            fork_options const opts = parse_fork_options();
            std::string const  id   = resolve_session_id(opts.id, "session.fork");
            std::string        error;
            auto               source = acp::load(id, error);
            if (!source) {
                throw soft_error{error.empty() ? "session not found: " + id + "\n" : error + "\n"};
            }
            std::size_t const count    = acp::turn_boundary_count(*source);
            std::size_t       boundary = count;
            if (opts.at.has_value()) {
                if (*opts.at == 0) {
                    throw usage_error{"prompt .session.fork: --at is 1-based\n"};
                }
                boundary = *opts.at - 1;
            }
            auto forked = acp::fork_session(id, boundary, error);
            if (!forked) {
                throw soft_error{error + "\n"};
            }
            if (!opts.title.empty()) {
                forked->title = opts.title;
                if (!acp::save(*forked, error)) {
                    throw soft_error{error + "\n"};
                }
            }
            if (opts.json) {
                context.out() +=
                  json{
                    {"sessionId",    forked->id},
                    {    "title", forked->title},
                }
                    .dump(2);
                context.out() += '\n';
            } else {
                context.out() += forked->id;
                context.out() += '\n';
            }
            co_return;
        }

        // ---- `.session.revert` ----------------------------------------------

        struct revert_options {
            std::string                id;
            std::optional<std::size_t> to;
            bool                       dry_run = false;
        };

        revert_options parse_revert_options() {
            revert_options opts;
            for (std::size_t i = 0; i < context.args().size(); ++i) {
                std::string_view const arg = context.args()[i];
                if (arg == "--dry-run") {
                    opts.dry_run = true;
                    continue;
                }
                if (arg == "--to") {
                    if (i + 1 >= context.args().size()) {
                        throw usage_error{"prompt .session.revert: --to needs a value\n"};
                    }
                    opts.to = parse_count(context.args()[++i], "session.revert", "--to");
                    continue;
                }
                if (arg.starts_with('-')) {
                    throw usage_error{std::format("prompt .session.revert: unknown option: {}\n", arg)};
                }
                if (!opts.id.empty()) {
                    throw usage_error{"prompt .session.revert: expected one session id\n"};
                }
                opts.id = std::string(arg);
            }
            if (!opts.to.has_value()) {
                throw usage_error{"prompt .session.revert: --to TURN is required\n"};
            }
            if (*opts.to == 0) {
                throw usage_error{"prompt .session.revert: --to is 1-based\n"};
            }
            return opts;
        }

        node_task execute_session_revert() {
            revert_options const opts = parse_revert_options();
            std::string const    id   = resolve_session_id(opts.id, "session.revert");
            std::string          error;
            auto                 record = acp::load(id, error);
            if (!record) {
                throw soft_error{error.empty() ? "session not found: " + id + "\n" : error + "\n"};
            }
            std::size_t const count    = acp::turn_boundary_count(*record);
            std::size_t const boundary = *opts.to - 1;
            if (*opts.to > count) {
                throw soft_error{std::format(
                  "prompt .session.revert: session has {} turn(s), cannot revert to turn {}\n",
                  count,
                  *opts.to)};
            }
            if (opts.dry_run) {
                context.out() += std::format(
                  "would revert {} to before turn {} (keep {} of {} turns)\n",
                  id,
                  *opts.to,
                  boundary,
                  count);
                co_return;
            }
            if (!acp::revert_session(id, boundary, error)) {
                throw soft_error{error + "\n"};
            }
            context.out() += std::format("reverted {} to before turn {} (kept {} turn(s))\n", id, *opts.to, boundary);
            co_return;
        }

        constexpr std::string_view help_session_list =
          R"HELP(Usage: prompt .session.list [--limit N] [--here] [--all] [--json]

List stored conversation sessions, newest first: id, last update, kind and
title. By default only TUI/ACP conversations are shown; `--all` also includes
one-turn CLI runs.

Options:
  --limit N   Show at most N sessions (default: 20)
  --here      Only sessions from the current working directory
  --all       Include CLI runs as well as conversations
  --json      Emit a JSON array
  -h, --help  Show this help message

See also: `.session.show`, `.session.fork`, `.session.revert`.
)HELP";

        constexpr std::string_view help_session_show =
          R"HELP(Usage: prompt .session.show [SESSION] [--json]

Print a stored conversation's session id, title and numbered turns. The turn
numbers are the anchors accepted by `.session.fork --at N` and
`.session.revert --to N`. SESSION defaults to the current session (the TUI
conversation or the last session used in this terminal/cwd).

Options:
  --json      Emit the session and its turns as JSON
  -h, --help  Show this help message
)HELP";

        constexpr std::string_view help_session_fork =
          R"HELP(Usage: prompt .session.fork [SESSION] [--at N] [--title T] [--json]

Fork a stored conversation: copy the turns before turn N (1-based) into a new
session and print its id. The source session is left untouched. With no `--at`
the whole conversation is copied (a fork at the head). SESSION defaults to the
current session.

Options:
  --at N      Fork before turn N as shown by `.session.show`
  --title T   Title for the new session (default: "<source> (fork)")
  --json      Emit {sessionId, title} as JSON
  -h, --help  Show this help message

Examples:
  prompt .session.fork sess_abc --at 3
  prompt .session.fork sess_abc --title "try another approach"
)HELP";

        constexpr std::string_view help_session_revert =
          R"HELP(Usage: prompt .session.revert [SESSION] --to N [--dry-run]

Cut a stored conversation back to before turn N (1-based): turn N and every
later turn are removed from the session. Reverting to turn 1 clears the session.
SESSION defaults to the current session.

Options:
  --to N      Turn number to revert to (required)
  --dry-run   Show what would be kept without changing anything
  -h, --help  Show this help message

Note: reverting a session that is currently open in a live TUI can be
overwritten when the TUI agent next persists; prefer the TUI's Revert command
for live conversations.
)HELP";

    } // namespace

    std::string session_show_title(tool_title_context const& ctx) {
        auto const operand = first_title_operand(ctx.args);
        if (!operand.empty()) {
            return "Show session " + std::string(operand);
        }
        return "Show session";
    }

    std::string session_fork_title(tool_title_context const& ctx) {
        auto const operand = first_title_operand(ctx.args, {"--at", "--title"});
        if (!operand.empty()) {
            return "Fork session " + std::string(operand);
        }
        return "Fork session";
    }

    std::string session_revert_title(tool_title_context const& ctx) {
        auto const operand = first_title_operand(ctx.args, {"--to"});
        if (!operand.empty()) {
            return "Revert session " + std::string(operand);
        }
        return "Revert session";
    }

    DANA_TOOL({
      .name           = "session.list",
      .summary        = "List stored conversation sessions, newest first.",
      .render_help_fn = help_session_list | dana::as_help,
      .step_fn        = &execute_session_list,
      .record         = false,
      .category       = dana::tool_category::history,
    });

    DANA_TOOL({
      .name           = "session.show",
      .summary        = "Show a stored conversation's numbered turns.",
      .render_help_fn = help_session_show | dana::as_help,
      .step_fn        = &execute_session_show,
      .title_fn       = &session_show_title,
      .record         = false,
      .category       = dana::tool_category::history,
    });

    DANA_TOOL({
      .name           = "session.fork",
      .summary        = "Fork a stored conversation at a turn boundary into a new session.",
      .render_help_fn = help_session_fork | dana::as_help,
      .step_fn        = &execute_session_fork,
      .title_fn       = &session_fork_title,
      .record         = false,
      .category       = dana::tool_category::history,
    });

    DANA_TOOL({
      .name           = "session.revert",
      .summary        = "Cut a stored conversation back to before a chosen turn.",
      .render_help_fn = help_session_revert | dana::as_help,
      .step_fn        = &execute_session_revert,
      .title_fn       = &session_revert_title,
      .record         = false,
      .category       = dana::tool_category::history,
    });

} // namespace dana
