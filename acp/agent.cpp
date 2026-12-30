#include "agent.hpp"

#include "../agents/agent_flags.hpp"
#include "../agents/naming.hpp"
#include "../agents/nodes.hpp"
#include "../agents/turn_driver.hpp"
#include "../ai/cli.hpp"
#include "../ai/session.hpp"
#include "../ai/sink_session.hpp"
#include "../ai/title.hpp"
#include "../ai/uuid.hpp"
#include "../core/config.hpp"
#include "../core/env.hpp"
#include "../core/environment.hpp"
#include "../core/fs.hpp"
#include "../core/state.hpp"
#include "../core/strings.hpp"
#include "../runtime/basic_context.hpp"
#include "../runtime/catalog_context.hpp"
#include "../runtime/chain_runner.hpp"
#include "../runtime/chain_session.hpp"
#include "../runtime/embed.hpp"
#include "../runtime/errors.hpp"
#include "../runtime/facts.hpp"
#include "../runtime/permission.hpp"
#include "../runtime/policy.hpp"
#include "../runtime/question.hpp"
#include "../runtime/stage.hpp"
#include "../runtime/terminal.hpp"
#include "../runtime/title.hpp"
#include "../runtime/tool_call.hpp"
#include "../runtime/tool_exec.hpp"
#include "../runtime/tool_registry.hpp"
#include "../runtime/tool_result.hpp"
#include "../ui/component.hpp"
#include "protocol.hpp"
#include "session.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <functional>
#include <memory>
#include <optional>
#include <poll.h>
#include <print>
#include <string>
#include <string_view>
#include <sys/socket.h>
#include <sys/wait.h>
#include <system_error>
#include <thread>
#include <type_traits>
#include <unistd.h>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

namespace dana::acp {

    namespace {

        // The web/chat loop keeps a conservative turn cap; native API loops are
        // unlimited and rely on compaction.
        constexpr int kChatMaxTurns = 25;

        // A chat submission is a turn too: it gives the TUI a command history
        // and keeps the session's timeline uniform with chain runs.
        std::string begin_chat_turn(std::string const& session_id, std::string const& input, std::string_view agent) {
            std::string error;
            auto const  turns = state::session_turns(session_id, error);
            auto const  ts    = state::now_seconds();

            state::turn_record turn;
            turn.id           = state::make_id("turn_");
            turn.session_id   = session_id;
            turn.parent_id    = turns.empty() ? std::string{} : turns.back().id;
            turn.seq          = static_cast<std::int64_t>(turns.size()) + 1;
            turn.ts           = ts;
            turn.kind         = "chat";
            turn.input        = input;
            turn.agent        = std::string(agent);
            turn.time_created = ts;
            turn.time_updated = ts;
            (void) state::append_turn(turn, error);
            return turn.id;
        }

        void finish_chat_turn(std::string const& turn_id, int exit_code) {
            if (turn_id.empty()) {
                return;
            }
            std::string error;
            auto        turn = state::load_turn(turn_id, error);
            if (!turn) {
                return;
            }
            turn->exit_code    = exit_code;
            turn->status       = state::turn_status::completed;
            turn->time_updated = state::now_seconds();
            (void) state::append_turn(*turn, error);
        }

        // ---- stdio transport -------------------------------------------------

        class stdio_connection {
          public:
            stdio_connection(int fd_in, int fd_out) : m_in(fd_in), m_out(fd_out) {}

            // timeout_ms < 0 blocks. nullopt means timeout or EOF; `eof()` tells
            // the two apart.
            std::optional<json> read(int timeout_ms) {
                for (;;) {
                    if (auto message = m_decoder.next()) {
                        return message;
                    }
                    pollfd    descriptor{.fd = m_in, .events = POLLIN, .revents = 0};
                    int const ready = ::poll(&descriptor, 1, timeout_ms);
                    if (ready == 0) {
                        return std::nullopt;
                    }
                    if (ready < 0) {
                        if (errno == EINTR) {
                            continue;
                        }
                        m_eof = true;
                        return std::nullopt;
                    }
                    char          buffer[8192];
                    ssize_t const count = ::read(m_in, buffer, sizeof(buffer));
                    if (count == 0) {
                        m_eof = true;
                        return std::nullopt;
                    }
                    if (count < 0) {
                        if (errno == EINTR) {
                            continue;
                        }
                        m_eof = true;
                        return std::nullopt;
                    }
                    m_decoder.feed(std::string_view(buffer, static_cast<std::size_t>(count)));
                }
            }

            bool write(json const& message) {
                std::string const bytes  = encode(message);
                std::size_t       offset = 0;
                while (offset < bytes.size()) {
                    ssize_t const count = ::write(m_out, bytes.data() + offset, bytes.size() - offset);
                    if (count <= 0) {
                        if (count < 0 && errno == EINTR) {
                            continue;
                        }
                        return false;
                    }
                    offset += static_cast<std::size_t>(count);
                }
                return true;
            }

            [[nodiscard]] bool eof() const {
                return m_eof;
            }

          private:
            int             m_in;
            int             m_out;
            message_decoder m_decoder;
            bool            m_eof = false;
        };

        // ---- session state ---------------------------------------------------

        [[nodiscard]] environment session_environment(environment base, std::filesystem::path const& cwd) {
            base.working_dir = cwd;
            base.git_root    = fs::find_git_root(cwd).value_or(cwd);
            return base;
        }

        // The ACP session policy: defaults, then user and project permission
        // files, then the project-scoped saved approvals as a fallback. Hard
        // read-only boundaries come from the agent's capability grant, not from
        // a separate policy ruleset.
        [[nodiscard]] permission::policy build_session_policy(environment const& env) {
            std::string                   error;
            auto const                    saved = state::permission_list(env.working_dir.string(), error);
            std::vector<permission::rule> grants;
            grants.reserve(saved.size());
            for (auto const& entry : saved) {
                grants.push_back(
                  {.action = entry.action, .resource = entry.resource, .verdict = permission::effect::allow});
            }
            auto        base         = permission::default_agent_policy();
            std::string config_error = {};
            auto const  user_rules   = permission::load_rules(permission::user_permissions_path(), config_error);
            if (!config_error.empty()) {
                std::println(stderr, "prompt: {}", config_error);
            }
            config_error.clear();
            auto const root          = env.git_root.empty() ? env.working_dir : env.git_root;
            auto const project_rules = permission::load_rules(root / ".prompt" / "permissions.json", config_error);
            if (!config_error.empty()) {
                std::println(stderr, "prompt: {}", config_error);
            }
            if (!user_rules.empty()) {
                base = permission::override_with(std::move(base), user_rules);
            }
            if (!project_rules.empty()) {
                base = permission::override_with(std::move(base), project_rules);
            }
            return permission::with_saved_grants(std::move(base), grants);
        }

        struct session_state final : ui::sink {
            session_state(environment base, std::filesystem::path cwd, agent_options const& settings)
              : env(session_environment(std::move(base), cwd)),
                engine(env),
                options(&settings) {
                record.cwd        = std::move(cwd);
                permission_policy = build_session_policy(env);
                config            = load_config(env.git_root);
            }

            session_record                    record;
            environment                       env;
            facts                             prior;
            stdin_source                      in;
            catalog_context                   ctx;
            std::optional<basic_context>      current;
            policy::engine                    engine;
            permission::policy                permission_policy;
            agent_options const*              options;
            app_config                        config;
            std::unique_ptr<ai::conversation> chat;
            ai::provider*                     instance = nullptr;
            ai::cli_options                   cli;
            bool                              native    = false;
            bool                              cancelled = false;

            // Rich UI sink state: callbacks bound to opaque tokens the client
            // echoes back in `session/action`.
            stdio_connection*                                                 connection = nullptr;
            std::unordered_map<std::string, std::function<void(json const&)>> actions;
            std::uint64_t                                                     next_action = 1;

            std::string bind_action(std::function<void(json const&)> handler) override {
                auto token = std::format("act_{:x}", next_action++);
                actions.emplace(token, std::move(handler));
                return token;
            }

            void emit_component(ui::wire_component const& component) override {
                // Persist the display data without the action tokens: a reloaded
                // component is display-only.
                record.timeline.push_back(json{
                  {     "kind",    "component"},
                  {"component", component.kind},
                  {     "data", component.data},
                });
                if (connection != nullptr) {
                    connection->write(
                      session_update(record.id,
                                     acp::component_update(component.kind, component.data, component.actions)));
                }
            }

            // Chain mode state: the accumulated context, the prompt script the
            // user has built, the last `.ai.*`/`.chat.*` that acted, and the
            // answer it produced (so `.reply` can send only the new text).
            std::string              chain_context;
            std::vector<std::string> chain_script;
            std::string              last_actor;
            std::string              last_answer;
            // Facts a later submission needs to continue the chain (currently
            // the `.symbol` symbol list and the ranges it emitted). Each chain
            // child reads this set and returns the updated one.
            facts chain_facts;
            // The turn currently being produced, so a tool call can snapshot the
            // facts it saw into that turn's delta.
            std::string current_turn;

            void bind() {
                current.emplace(std::string_view{}, text::string_views{}, prior, env, in);
                ctx = catalog_context{
                  .session_id = record.id,
                  .workspace  = record.cwd.string(),
                  .prior      = &prior,
                  .granted    = current->granted(),
                };
            }
        };

        // Facts that make sense across separate TUI chain submissions. Everything
        // else (turn-local answers, `no_changes`, save targets, ...) must not leak
        // into the next submission.
        constexpr std::array<fact_keys, 5> kChainFactKeys = {
          fact_keys::symbol_names,
          fact_keys::symbol_files,
          fact_keys::symbol_ranges,
          fact_keys::ai_provider,
          fact_keys::ai_answer,
        };

        void merge_chain_facts(facts& target, facts const& source) {
            for (auto const key : kChainFactKeys) {
                if (auto const value = source.get(key)) {
                    target.set(key, *value);
                }
            }
        }

        [[nodiscard]] json chain_facts_to_json(facts const& value) {
            json out = json::object();
            for (auto const& entry : value.entries()) {
                out[std::string(to_string(entry.key))] = entry.value;
            }
            return out;
        }

        [[nodiscard]] facts chain_facts_from_json(json const& value) {
            facts out;
            if (!value.is_object()) {
                return out;
            }
            for (auto const key : kChainFactKeys) {
                auto const item = value.find(std::string(to_string(key)));
                if (item != value.end() && item->is_string()) {
                    out.set(key, item->get<std::string>());
                }
            }
            return out;
        }

        [[nodiscard]] std::string kind_for(std::string_view name) {
            if (name == "read" || name == "files") {
                return "read";
            }
            if (name == "grep" || name == "glob") {
                return "search";
            }
            if (name == "edit" || name == "write") {
                return "edit";
            }
            if (name == "cli" || name == "run") {
                return "execute";
            }
            return "other";
        }

        [[nodiscard]] json tool_content(std::string_view text) {
            return json::array({
              json{
                   {"type", "content"},
                   {"content", json{{"type", "text"}, {"text", text}}},
                   },
            });
        }

        // ---- durable display timeline ----------------------------------------

        json* timeline_find(session_state& session, std::string_view kind, std::string_view id) {
            if (id.empty()) {
                return nullptr;
            }
            for (auto& item : session.record.timeline) {
                if (item.is_object() && item.value("kind", std::string{}) == kind &&
                    item.value("id", std::string{}) == id)
                {
                    return &item;
                }
            }
            return nullptr;
        }

        void timeline_append_text(
          session_state&   session,
          std::string_view kind,
          std::string_view id,
          std::string_view text) {
            if (text.empty()) {
                return;
            }
            if (auto* item = timeline_find(session, kind, id)) {
                (*item)["text"] = item->value("text", std::string{}) + std::string(text);
                return;
            }
            json entry{
              {"kind", std::string(kind)},
              {"text", std::string(text)},
            };
            if (!id.empty()) {
                entry["id"] = std::string(id);
            }
            session.record.timeline.push_back(std::move(entry));
        }

        void timeline_push(session_state& session, json entry) {
            session.record.timeline.push_back(std::move(entry));
        }

        void timeline_component_append(
          session_state&   session,
          std::string_view component_kind,
          std::string_view id,
          json const&      data) {
            if (!id.empty()) {
                for (auto& item : session.record.timeline) {
                    if (!item.is_object() || item.value("kind", std::string{}) != "component" ||
                        item.value("id", std::string{}) != id ||
                        item.value("component", std::string{}) != component_kind)
                    {
                        continue;
                    }
                    auto& stored = item["data"];
                    if (data.contains("text") && data["text"].is_string()) {
                        stored["text"] = stored.value("text", std::string{}) + data["text"].get<std::string>();
                    }
                    for (auto const& [key, value] : data.items()) {
                        if (key != "text") {
                            stored[key] = value;
                        }
                    }
                    return;
                }
            }
            json entry{
              {     "kind",                 "component"},
              {"component", std::string(component_kind)},
              {     "data",                        data},
            };
            if (!id.empty()) {
                entry["id"] = std::string(id);
            }
            session.record.timeline.push_back(std::move(entry));
        }

        void timeline_tool_start(
          session_state&   session,
          std::string_view id,
          std::string_view title,
          std::string_view name,
          std::string_view status) {
            json entry{
              {  "kind",              "tool"},
              {    "id",     std::string(id)},
              { "title",  std::string(title)},
              {  "name",   std::string(name)},
              {"status", std::string(status)},
            };
            session.record.timeline.push_back(std::move(entry));
        }

        void timeline_tool_finish(
          session_state&   session,
          std::string_view id,
          std::string_view status,
          std::string_view detail,
          bool             folded    = false,
          int              exit_code = -1) {
            if (auto* item = timeline_find(session, "tool", id)) {
                if (!status.empty()) {
                    (*item)["status"] = std::string(status);
                }
                if (!detail.empty()) {
                    (*item)["detail"] = std::string(detail);
                }
                if (folded) {
                    (*item)["folded"] = true;
                }
                if (exit_code >= 0) {
                    (*item)["exitCode"] = exit_code;
                }
                return;
            }
            json entry{
              {  "kind",              "tool"},
              {    "id",     std::string(id)},
              {"status", std::string(status)},
              {"detail", std::string(detail)},
            };
            if (folded) {
                entry["folded"] = true;
            }
            if (exit_code >= 0) {
                entry["exitCode"] = exit_code;
            }
            session.record.timeline.push_back(std::move(entry));
        }

        [[nodiscard]] std::int64_t elapsed_ms(std::chrono::steady_clock::time_point start) {
            return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start)
              .count();
        }

        [[nodiscard]] json usage_payload(ai::token_usage const& usage) {
            if (usage.empty()) {
                return {};
            }
            return json{
              {    "promptTokens",     usage.prompt_tokens},
              {"completionTokens", usage.completion_tokens},
              {     "totalTokens",      usage.total_tokens},
            };
        }

        void timeline_set_meta(
          session_state&   session,
          std::string_view kind,
          std::string_view id,
          std::string_view agent,
          std::int64_t     duration_ms,
          json const&      usage,
          std::string_view model = {}) {
            auto* item = timeline_find(session, kind, id);
            if (item == nullptr) {
                return;
            }
            if (!agent.empty()) {
                (*item)["agent"] = std::string(agent);
            }
            if (!model.empty()) {
                (*item)["model"] = std::string(model);
            }
            if (duration_ms >= 0) {
                (*item)["durationMs"] = duration_ms;
            }
            if (usage.is_object() && !usage.empty()) {
                (*item)["usage"] = usage;
            }
        }

        [[nodiscard]] std::string tool_title(tool_call::call const& call, bool const include_description) {
            try {
                return tool_call::describe(call, include_description);
            } catch (std::exception const&) {
                return call.name;
            }
        }

        // Render one chain token back into script form, quoting it when it holds
        // whitespace or quotes so the displayed script stays unambiguous. A note
        // text that starts with `.` is quoted too, otherwise an invalid step like
        // `.fdsafdsaf` would display as `.note .fdsafdsaf` and read like a chain.
        [[nodiscard]] std::string quote_token(std::string const& token, bool quote_dot = false) {
            bool needs_quotes = token.empty() || (quote_dot && token.front() == '.');
            for (char const c : token) {
                if (std::isspace(static_cast<std::uint8_t>(c)) != 0 || c == '"') {
                    needs_quotes = true;
                    break;
                }
            }
            if (!needs_quotes) {
                return token;
            }
            std::string out = "\"";
            for (char const c : token) {
                if (c == '"' || c == '\\') {
                    out += '\\';
                }
                out += c;
            }
            out += '"';
            return out;
        }

        // The script line the TUI shows for a submission. A bare message becomes
        // an explicit `.note "..."`; a real chain keeps its own tokens.
        [[nodiscard]] std::string display_chain_line(std::string_view user_text) {
            std::vector<std::string> const tokens = tokenize_chain(user_text);
            bool                           chain  = false;
            if (!tokens.empty() && tokens.front().size() > 1 && tokens.front().front() == '.') {
                std::string_view const name(tokens.front().data() + 1, tokens.front().size() - 1);
                chain = name == "reply" || find_tool(name) != nullptr;
            }
            if (!chain) {
                std::string const text(user_text);
                return ".note " + quote_token(text, !text.empty() && text.front() == '.');
            }
            std::string line;
            bool const  note_line = !tokens.empty() && tokens.front() == ".note";
            for (std::size_t index = 0; index < tokens.size(); ++index) {
                if (!line.empty()) {
                    line += ' ';
                }
                // A note's operands are note text, so a leading `.` is quoted to
                // keep a restored script identical to the one shown live.
                line += quote_token(tokens[index], note_line && index > 0);
            }
            return line;
        }

        [[nodiscard]] std::vector<std::string> catalog_args(std::string_view mode) {
            return {"--for", std::string(mode)};
        }

        [[nodiscard]] std::string build_catalog(session_state& session, std::string_view mode) {
            std::vector<std::string> const args = catalog_args(mode);
            dynamic_scope const            scope{*session.current};
            return run_sub_tool("tools", text::string_views(args)).out();
        }

        // The tool names a read-only agent may use. The catalog itself is shared;
        // the agent only narrows the advertised set.
        [[nodiscard]] bool agent_allows_tool(std::string_view agent, std::string_view tool) {
            if (agent != "plan") {
                return true;
            }
            return tool != "edit" && tool != "write" && tool != "run";
        }

        [[nodiscard]] std::vector<nlohmann::json> build_native_tools(session_state& session) {
            std::string const catalog = build_catalog(session, "native");
            nlohmann::json    parsed  = nlohmann::json::parse(catalog, nullptr, false);
            if (parsed.is_discarded() || !parsed.is_array()) {
                throw soft_error{"acp: could not build the native tool catalog\n"};
            }
            std::vector<nlohmann::json> tools;
            tools.reserve(parsed.size());
            for (auto& tool : parsed) {
                if (!tool.is_object()) {
                    continue;
                }
                std::string const name = tool.value("name", std::string{});
                if (agent_allows_tool(session.record.agent, name)) {
                    tools.push_back(std::move(tool));
                }
            }
            return tools;
        }

        // The agent's instruction block for the first turn. `plain` adds nothing
        // (one turn, no tools); `plan` is read-only; `build` is the full coding
        // agent. The text mirrors the chain agents so the ACP and the prompts
        // behave the same way.
        [[nodiscard]] std::string_view agent_instructions(std::string_view agent, bool native) {
            if (agent == "plain") {
                return {};
            }
            if (agent == "plan") {
                return "You are in PLAN MODE. Your goal is to produce a detailed, decision-complete\n"
                       "implementation plan before writing any code. You are READ-ONLY: do NOT edit or\n"
                       "write files and do NOT run a command that changes the workspace. Use the\n"
                       "provided read-only tools to inspect the code, ask the user when something is\n"
                       "unclear, then answer with a structured plan (goal, approach, files, risks,\n"
                       "test plan). Do not emit a tool call in the final answer.\n";
            }
            if (native) {
                return "You are the planner of a coding agent. Call the provided tools to inspect\n"
                       "and change the workspace. The harness runs each call and returns its\n"
                       "output as a tool result. Work until the task is complete, then answer in\n"
                       "plain prose with no tool call.\n";
            }
            return "You are the planner of a coding agent. You do NOT run anything yourself and\n"
                   "you have no terminal of your own. Instead you emit a JSON tool call; an\n"
                   "external harness runs it in the user's workspace and sends you the output as a\n"
                   "`### Tool: <name>` message. Work until the task is complete, then answer in\n"
                   "plain prose with NO tool block.\n";
        }

        [[nodiscard]] bool open_conversation(session_state& session, std::string& error) {
            try {
                auto const setup =
                  ai::prepare_sink(session.options->provider, text::string_views(session.options->provider_args));
                session.instance = setup.instance;
                session.cli      = setup.options;
                if (session.current) {
                    session.current->set_api_mode(session.instance->info().api);
                }
                if (session.cli.context_tokens != 0) {
                    session.record.context_limit = static_cast<std::int64_t>(session.cli.context_tokens);
                }

                // Browser-session providers (gap, chat.*) need the signed-in
                // cookies loaded before the conversation can open. The agent
                // loop already supports the non-native text tool-call path, so
                // these providers work too; they just cannot use native tools.
                ai::session::match match;
                if (session.instance->info().needs_session) {
                    ai::session::options session_options;
                    session_options.browser   = session.cli.browser;
                    session_options.profile   = session.cli.profile;
                    session_options.family    = session.cli.family;
                    session_options.open_only = session.cli.open_only;
                    session_options.exact     = session.cli.exact;
                    auto found = ai::session::load(session.instance->info().session_target, session_options);
                    if (!found) {
                        error = "acp: no signed-in session found for " + session.instance->info().session_target +
                                "; open " + session.instance->info().origin + " in a browser once";
                        return false;
                    }
                    match = std::move(*found);
                }

                std::string const model =
                  session.instance->resolve_model(session.cli.model, session.instance->info().default_base_url);

                ai::open_options open;
                open.system              = session.cli.system;
                open.model               = model;
                open.debug               = session.cli.debug;
                open.timeout             = session.cli.timeout;
                open.base_url            = session.cli.base_url;
                open.api_key             = session.cli.api_key;
                open.params              = session.cli.params;
                open.history             = session.record.history;
                open.messages            = session.record.messages;
                open.catalog_fingerprint = session.record.catalog_fingerprint;
                open.context_tokens      = session.cli.context_tokens;
                open.reserved_completion = session.cli.reserved_completion;
                open.focus               = session.cli.focus;

                // `plain` is one turn with no tools, so it never advertises the
                // native catalog even on a native provider.
                session.native = session.instance->info().native_tools && session.record.agent != "plain";
                if (session.native) {
                    open.tools = build_native_tools(session);
                }
                session.chat            = session.instance->open(match, model, open);
                session.record.provider = session.instance->info().name;
                session.record.model    = model;
                return true;
            } catch (std::exception const& failure) {
                error = failure.what();
                return false;
            }
        }

        [[nodiscard]] std::string initial_message(session_state& session, std::string_view user_text, bool resumed) {
            std::string out;
            if (!resumed) {
                std::string_view const instructions = agent_instructions(session.record.agent, session.native);
                if (!instructions.empty()) {
                    out += "# Agent\n\n";
                    out += instructions;
                    out += "\nWorkspace: ";
                    out += session.record.cwd.string();
                    out += "\n\n";
                }
                // `plain` has no tools, so it needs neither the catalog nor the
                // workspace header.
                if (!session.native && session.record.agent != "plain") {
                    out += build_catalog(session, "chat");
                    out += "\n\n";
                }
            }
            out += user_text;
            return out;
        }

        void persist(session_state& session) {
            if (session.chat != nullptr) {
                session.record.history             = session.chat->history();
                session.record.messages            = session.chat->messages();
                session.record.catalog_fingerprint = session.chat->catalog_fingerprint();
            }
            session.record.chain_facts = chain_facts_to_json(session.chain_facts);
            session.record.updated =
              std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count();
            std::string ignored;
            (void) save(session.record, ignored);
        }

        enum struct permission_result : std::uint8_t {
            allow_once,
            allow_always,
            reject,
            cancelled,
        };

        // ---- the server ------------------------------------------------------

        class server {
          public:
            explicit server(agent_options options)
              : m_options(std::move(options)),
                m_connection(STDIN_FILENO, STDOUT_FILENO) {}

            int run() {
                environment const base = make_environment();
                for (;;) {
                    auto message = m_connection.read(-1);
                    if (!message) {
                        break;
                    }
                    if (!message->is_object()) {
                        continue;
                    }
                    if (auto const method = message->find("method"); method != message->end()) {
                        if (!message->contains("id")) {
                            handle_notification(*message);
                            continue;
                        }
                        m_connection.write(handle_request(*message, base));
                    }
                }
                return 0;
            }

          private:
            json error_for(json const& request, int code, std::string_view message) const {
                auto const request_id = request.contains("id") ? request["id"] : json(nullptr);
                if (request_id.is_number_integer()) {
                    return make_error_response(request_id.get<std::int64_t>(), code, message);
                }
                return make_error_response(0, code, message);
            }

            static bool has_id(json const& request) {
                return request.is_object() && request.contains("id") && !request["id"].is_null();
            }

            void handle_notification(json const& message) {
                std::string const method = message.value("method", std::string{});
                auto const        params = message.value("params", json::object());
                auto const        found  = m_sessions.find(params.value("sessionId", std::string{}));
                if (found == m_sessions.end()) {
                    return;
                }
                if (method == "session/cancel") {
                    found->second->cancelled = true;
                    return;
                }
                if (method == "session/action") {
                    auto const token = params.value("token", std::string{});
                    if (token.empty()) {
                        return;
                    }
                    auto& session = *found->second;
                    auto  it      = session.actions.find(token);
                    if (it == session.actions.end()) {
                        return;
                    }
                    auto handler = std::move(it->second);
                    session.actions.erase(it);
                    auto const payload = params.value("payload", json::object());
                    try {
                        handler(payload);
                    } catch (std::exception const& failure) {
                        session.emit_component(ui::wire_component{
                          .kind = "alert",
                          .data =
                            json{
                                 {"level", "error"},
                                 {"title", "Action failed"},
                                 {"body", failure.what()},
                                 },
                        });
                    }
                }
            }

            json handle_request(json const& request, environment const& base) {
                if (!request.contains("id") || !request["id"].is_number_integer()) {
                    return error_for(request, kInvalidRequest, "request needs an integer id");
                }
                std::string const method = request.value("method", std::string{});
                json const        params = request.value("params", json::object());

                if (method == "initialize") {
                    m_initialized = true;
                    int version   = kProtocolVersion;
                    if (params.is_object() && params.contains("protocolVersion") &&
                        params["protocolVersion"].is_number_integer())
                    {
                        version = params["protocolVersion"].get<int>();
                    }
                    json agents = json::array();
                    for (auto const& info : agents::agent_nodes()) {
                        agents.push_back(json{
                          {       "name",        std::string(info.name)},
                          {      "title",        std::string(info.name)},
                          {"description", std::string(info.description)},
                        });
                    }
                    return make_response(
                      request.at("id"),
                      json{
                        {"protocolVersion", version},
                        {
                         "agentCapabilities", {
                            {"loadSession", true},
                            {
                              "promptCapabilities",
                              {
                                {"image", false},
                                {"audio", false},
                                {"embeddedContext", true},
                              },
                            },
                            {
                              "mcpCapabilities",
                              {
                                {"http", false},
                                {"sse", false},
                              },
                            },
                            {
                              "sessionCapabilities",
                              {
                                {"resume", json::object()},
                                {"close", json::object()},
                              },
                            },
                          }, },
                        {
                         "agentInfo", {
                            {"name", "dana"},
                            {"title", "Dana"},
                            {"version", "1"},
                          }, },
                        {"agents", agents},
                    });
                }
                if (!m_initialized) {
                    return error_for(request, kInvalidRequest, "initialize must be called first");
                }
                if (method == "authenticate" || method == "logout") {
                    return make_response(request.at("id"), json::object());
                }
                if (method == "session/new") {
                    return new_session(request, params, base);
                }
                if (method == "session/load" || method == "session/resume") {
                    return load_session(request, params, base, method == "session/load");
                }
                if (method == "session/prompt") {
                    return prompt(request, params);
                }
                if (method == "session/rename") {
                    std::string const id    = params.value("sessionId", std::string{});
                    std::string const title = params.value("title", std::string{});
                    auto const        found = m_sessions.find(id);
                    if (found == m_sessions.end()) {
                        return error_for(request, kInvalidParams, "session/rename: unknown session");
                    }
                    session_state& session      = *found->second;
                    session.record.title        = title;
                    session.record.title_source = title.empty() ? std::string{} : std::string{"user"};
                    persist(session);
                    emit_title(session);
                    return make_response(request.at("id"), json::object());
                }
                if (method == "session/set_agent") {
                    std::string const id    = params.value("sessionId", std::string{});
                    std::string const agent = params.value("agent", std::string{});
                    auto const        found = m_sessions.find(id);
                    if (found == m_sessions.end()) {
                        return error_for(request, kInvalidParams, "session/set_agent: unknown session");
                    }
                    session_state& session = *found->second;
                    if (agent.empty()) {
                        return error_for(request, kInvalidParams, "session/set_agent: agent is required");
                    }
                    session.record.agent      = agent;
                    session.permission_policy = build_session_policy(session.env);
                    // Rebuild the conversation so the new agent's tool set takes
                    // effect. Sync the live transcript into the record first,
                    // then reopen; `open_conversation` replays it, so the
                    // conversation is preserved.
                    if (!m_options.echo && !m_options.chain && session.chat != nullptr) {
                        persist(session);
                        std::string open_error;
                        if (!open_conversation(session, open_error)) {
                            return error_for(request, kInternalError, open_error);
                        }
                    }
                    persist(session);
                    emit_usage(session);
                    return make_response(request.at("id"), json::object());
                }
                if (method == "session/close") {
                    std::string const id = params.value("sessionId", std::string{});
                    m_sessions.erase(id);
                    return make_response(request.at("id"), json::object());
                }
                if (method == "session/reset") {
                    // A client-side "clear" also drops the chain state, otherwise
                    // the next submission would replay the old script/context.
                    std::string const id    = params.value("sessionId", std::string{});
                    auto const        found = m_sessions.find(id);
                    if (found == m_sessions.end()) {
                        return error_for(request, kInvalidParams, "session/reset: unknown session");
                    }
                    session_state& session = *found->second;
                    session.chain_context.clear();
                    session.chain_script.clear();
                    session.last_actor.clear();
                    session.last_answer.clear();
                    session.chain_facts.clear();
                    dana::chain_session::clear(dana::terminal::current(), session.record.cwd);
                    session.record.history        = json::array();
                    session.record.messages       = json::array();
                    session.record.timeline       = json::array();
                    session.record.turns          = json::array();
                    session.record.tokens_input   = 0;
                    session.record.tokens_output  = 0;
                    session.record.tokens_total   = 0;
                    session.record.context_tokens = 0;
                    if (session.chat != nullptr) {
                        // Reopen the provider conversation from the now-empty
                        // history so the next turn starts clean.
                        session.chat.reset();
                        std::string open_error;
                        if (!open_conversation(session, open_error)) {
                            return error_for(request, kInternalError, open_error);
                        }
                    }
                    emit_usage(session);
                    persist(session);
                    return make_response(request.at("id"), json::object());
                }
                if (method == "session/revert") {
                    std::string const id    = params.value("sessionId", std::string{});
                    auto const        found = m_sessions.find(id);
                    if (found == m_sessions.end()) {
                        return error_for(request, kInvalidParams, "session/revert: unknown session");
                    }
                    if (!params.contains("boundary") || !params["boundary"].is_number_integer()) {
                        return error_for(request, kInvalidParams, "session/revert: boundary is required");
                    }
                    auto const boundary = params["boundary"].get<std::int64_t>();
                    if (boundary < 0) {
                        return error_for(request, kInvalidParams, "session/revert: boundary must be non-negative");
                    }
                    session_state& session = *found->second;
                    persist(session);
                    session_record const backup = session.record;
                    std::string          error;
                    if (!truncate_record(session.record, static_cast<std::size_t>(boundary), error)) {
                        return error_for(request, kInvalidParams, error);
                    }
                    if (m_options.chain) {
                        restore_chain(session);
                        dana::chain_session::clear(dana::terminal::current(), session.record.cwd);
                        m_connection.write(
                          session_update(session.record.id, chain_script_update(chain_script_text(session))));
                    } else if (!m_options.echo && session.chat != nullptr) {
                        session.chat.reset();
                        std::string open_error;
                        if (!open_conversation(session, open_error)) {
                            session.record = backup;
                            session.chat.reset();
                            std::string ignored;
                            (void) open_conversation(session, ignored);
                            return error_for(request, kInternalError, open_error);
                        }
                    }
                    emit_usage(session);
                    persist(session);
                    return make_response(request.at("id"), json::object());
                }
                if (method == "session/fork") {
                    std::string const id    = params.value("sessionId", std::string{});
                    auto const        found = m_sessions.find(id);
                    if (found == m_sessions.end()) {
                        return error_for(request, kInvalidParams, "session/fork: unknown session");
                    }
                    if (!params.contains("boundary") || !params["boundary"].is_number_integer()) {
                        return error_for(request, kInvalidParams, "session/fork: boundary is required");
                    }
                    auto const boundary = params["boundary"].get<std::int64_t>();
                    if (boundary < 0) {
                        return error_for(request, kInvalidParams, "session/fork: boundary must be non-negative");
                    }
                    session_state& session = *found->second;
                    persist(session);
                    session_record forked;
                    std::string    error;
                    if (!fork_record(session.record, static_cast<std::size_t>(boundary), forked, error)) {
                        return error_for(request, kInvalidParams, error);
                    }
                    if (params.contains("title") && params["title"].is_string()) {
                        std::string const title = params["title"].get<std::string>();
                        if (!title.empty()) {
                            forked.title = title;
                        }
                    }
                    if (!save(forked, error)) {
                        return error_for(request, kInternalError, error);
                    }
                    return make_response(
                      request.at("id"),
                      json{
                        {"sessionId",    forked.id},
                        {    "title", forked.title},
                    });
                }
                return error_for(request, kMethodNotFound, "method not found: " + std::string(method));
            }

            json new_session(json const& request, json const& params, environment const& base) {
                std::string const cwd = params.value("cwd", std::string{});
                if (cwd.empty() || !std::filesystem::path(cwd).is_absolute()) {
                    return error_for(request, kInvalidParams, "session/new: cwd must be an absolute path");
                }
                auto session               = std::make_unique<session_state>(base, cwd, m_options);
                session->connection        = &m_connection;
                session->record.id         = "sess_" + ai::uuid4();
                session->record.agent      = params.value("agent", m_options.agent);
                session->permission_policy = build_session_policy(session->env);
                session->record.created =
                  std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count();
                session->record.updated = session->record.created;
                // A fresh TUI session can continue the chain state a standalone
                // `prompt ...` invocation left in this terminal (and cwd).
                if (params.value("continue_terminal", false)) {
                    if (auto const stored = dana::chain_session::load(dana::terminal::current(), session->record.cwd)) {
                        session->chain_context = stored->context;
                        session->last_actor    = stored->actor;
                        session->last_answer   = stored->answer;
                    }
                }
                session->bind();

                if (!m_options.echo && !m_options.chain) {
                    std::string error;
                    if (!open_conversation(*session, error)) {
                        return error_for(request, kInternalError, error);
                    }
                }
                std::string const id    = session->record.id;
                std::string const model = session->record.model;
                persist(*session);
                m_sessions.emplace(id, std::move(session));
                return make_response(
                  request.at("id"),
                  json{
                    {"sessionId",    id},
                    {    "model", model},
                });
            }

            json load_session(json const& request, json const& params, environment const& base, bool replay) {
                std::string const id = params.value("sessionId", std::string{});
                std::string       error;
                auto              record = load(id, error);
                if (!error.empty()) {
                    return error_for(request, kInternalError, error);
                }
                if (!record) {
                    return error_for(request, kResourceNotFound, "session not found: " + id);
                }
                std::string const cwd = params.value("cwd", record->cwd.string());
                if (cwd.empty() || !std::filesystem::path(cwd).is_absolute()) {
                    return error_for(request, kInvalidParams, "session/load: cwd must be an absolute path");
                }
                record->cwd = cwd;
                if (params.contains("agent") && params["agent"].is_string()) {
                    std::string const agent = params["agent"].get<std::string>();
                    if (!agent.empty()) {
                        record->agent = agent;
                    }
                }

                auto session               = std::make_unique<session_state>(base, cwd, m_options);
                session->connection        = &m_connection;
                session->record            = std::move(*record);
                session->permission_policy = build_session_policy(session->env);
                session->bind();
                if (m_options.chain) {
                    restore_chain(*session);
                    if (!session->chain_script.empty()) {
                        m_connection.write(
                          session_update(session->record.id, chain_script_update(chain_script_text(*session))));
                    }
                }
                if (!m_options.echo && !m_options.chain) {
                    std::string open_error;
                    if (!open_conversation(*session, open_error)) {
                        return error_for(request, kInternalError, open_error);
                    }
                }
                if (replay) {
                    replay_history(*session);
                }
                emit_usage(*session);
                m_sessions.emplace(session->record.id, std::move(session));
                return make_response(request.at("id"), json::object());
            }

            void replay_history(session_state const& session) {
                std::size_t index = 0;
                for (auto const& turn : session.record.history) {
                    if (!turn.is_object()) {
                        continue;
                    }
                    std::string const role = turn.value("role", "");
                    std::string const text = turn.value("text", "");
                    if (text.empty()) {
                        continue;
                    }
                    std::string const message_id = "replay_" + std::to_string(index++);
                    if (role == "user") {
                        m_connection.write(session_update(session.record.id, user_message_update(text, message_id)));
                    } else if (role == "assistant") {
                        m_connection.write(session_update(session.record.id, agent_message_update(text, message_id)));
                    }
                }
                // Replay stored components without action tokens so a reloaded
                // session shows them as display-only.
                for (auto const& item : session.record.timeline) {
                    if (!item.is_object() || item.value("kind", std::string{}) != "component") {
                        continue;
                    }
                    auto const kind = item.value("component", std::string{});
                    auto const data = item.value("data", json::object());
                    if (!kind.empty()) {
                        m_connection.write(session_update(session.record.id, component_update(kind, data)));
                    }
                }
            }

            json prompt(json const& request, json const& params) {
                std::string const id    = params.value("sessionId", std::string{});
                auto const        found = m_sessions.find(id);
                if (found == m_sessions.end()) {
                    return error_for(request, kResourceNotFound, "session not found: " + id);
                }
                session_state& session = *found->second;
                session.cancelled      = false;

                std::string const text = prompt_text(params.value("prompt", json::array()));
                if (text.empty()) {
                    return error_for(request, kInvalidParams, "session/prompt: prompt has no text content");
                }
                if (session.record.title.empty()) {
                    apply_offline_title(session, text);
                }

                if (m_options.echo) {
                    append_turn_boundary(session.record, text);
                    m_connection.write(session_update(id, user_message_update(text, "user_" + ai::uuid4())));
                    m_connection.write(session_update(id, agent_message_update(text, "agent_" + ai::uuid4())));
                    session.record.history.push_back(json{
                      {"role", "user"},
                      {"text",   text},
                    });
                    session.record.history.push_back(json{
                      {"role", "assistant"},
                      {"text",        text},
                    });
                    persist(session);
                    return make_response(request.at("id"),
                                         json{
                                           {"stopReason", "end_turn"},
                    });
                }

                std::string reason;
                try {
                    reason = m_options.chain ? run_chain(session, text) : run_prompt(session, text);
                } catch (std::exception const& failure) {
                    return error_for(request, kInternalError, failure.what());
                }
                if (reason == "end_turn") {
                    // The chain may have published facts (e.g. `.symbol` symbols)
                    // that make the title hint more specific.
                    if (session.record.title.empty() || session.record.title_source == "offline") {
                        apply_offline_title(session, text);
                    }
                    maybe_ai_title(session, text);
                }
                return make_response(request.at("id"),
                                     json{
                                       {"stopReason", reason},
                });
            }

            [[nodiscard]] bool poll_cancel(session_state& session) {
                if (session.cancelled) {
                    return true;
                }
                for (;;) {
                    auto message = m_connection.read(0);
                    if (!message) {
                        break;
                    }
                    if (message->contains("method") && message->value("method", "") == "session/cancel") {
                        session.cancelled = true;
                    }
                }
                return session.cancelled;
            }

            permission_result
            request_permission(session_state& session, tool_call::call const& call, std::string const& title = {}) {
                json const options = json::array({
                  json{  {"optionId", "allow-once"},             {"name", "Allow once"},   {"kind", "allow_once"}},
                  json{{"optionId", "allow-always"}, {"name", "Allow for this session"}, {"kind", "allow_always"}},
                  json{ {"optionId", "reject-once"},                 {"name", "Reject"},  {"kind", "reject_once"}},
                });
                json const params{
                  {"sessionId", session.record.id},
                  {
                   "toolCall", {
                      {"toolCallId", call.id},
                      {"title", title.empty() ? tool_title(call, session.config.cli_description) : title},
                      {"name", call.name},
                      {"kind", kind_for(call.name)},
                      {"rawInput", call.input},
                    }, },
                  {"options", options},
                };
                std::int64_t const request_id = m_next_request_id++;
                m_connection.write(make_request(request_id, "session/request_permission", params));

                for (;;) {
                    auto message = m_connection.read(-1);
                    if (!message) {
                        session.cancelled = true;
                        return permission_result::cancelled;
                    }
                    if (message->contains("method")) {
                        if (message->value("method", "") == "session/cancel") {
                            session.cancelled = true;
                            return permission_result::cancelled;
                        }
                        continue;
                    }
                    if (!message->contains("id") || !(*message)["id"].is_number_integer() ||
                        (*message)["id"].get<std::int64_t>() != request_id)
                    {
                        continue;
                    }
                    auto const        result  = message->value("result", json::object());
                    auto const        outcome = result.value("outcome", json::object());
                    std::string const kind    = outcome.value("outcome", "");
                    if (kind == "cancelled") {
                        session.cancelled = true;
                        return permission_result::cancelled;
                    }
                    std::string const option = outcome.value("optionId", "");
                    if (option == "allow-once") {
                        return permission_result::allow_once;
                    }
                    if (option == "allow-always") {
                        return permission_result::allow_always;
                    }
                    return permission_result::reject;
                }
            }

            // Ask the editor a structured question. The client answers with one
            // entry per question (`selected` labels plus optional `custom` text)
            // or cancels the turn.
            std::optional<question::answer> request_question(session_state&                     session,
                                                             std::vector<question::item> const& items) {
                nlohmann::json questions = json::array();
                for (auto const& item : items) {
                    nlohmann::json options = json::array();
                    for (auto const& option : item.options) {
                        options.push_back({
                          {      "label",       option.label},
                          {"description", option.description},
                        });
                    }
                    questions.push_back({
                      {"question",      item.question},
                      {  "header",        item.header},
                      {"multiple",      item.multiple},
                      { "options", std::move(options)},
                    });
                }
                json const params{
                  {"sessionId",    session.record.id},
                  {"questions", std::move(questions)},
                };
                std::int64_t const request_id = m_next_request_id++;
                m_connection.write(make_request(request_id, "session/request_question", params));

                for (;;) {
                    auto message = m_connection.read(-1);
                    if (!message) {
                        session.cancelled = true;
                        return std::nullopt;
                    }
                    if (message->contains("method")) {
                        if (message->value("method", "") == "session/cancel") {
                            session.cancelled = true;
                            return std::nullopt;
                        }
                        continue;
                    }
                    if (!message->contains("id") || !(*message)["id"].is_number_integer() ||
                        (*message)["id"].get<std::int64_t>() != request_id)
                    {
                        continue;
                    }
                    auto const result = message->value("result", json::object());
                    if (result.value("cancelled", false)) {
                        return std::nullopt;
                    }
                    question::answer answer;
                    auto const       entries = result.value("answers", json::array());
                    answer.selected.resize(entries.size());
                    answer.custom.resize(entries.size());
                    for (std::size_t index = 0; index < entries.size(); ++index) {
                        auto const& entry = entries[index];
                        for (auto const& label : entry.value("selected", json::array())) {
                            if (label.is_string()) {
                                answer.selected[index].push_back(label.get<std::string>());
                            }
                        }
                        answer.custom[index] = entry.value("custom", std::string{});
                    }
                    return answer;
                }
            }

            void emit_usage(session_state const& session) {
                m_connection.write(session_update(
                  session.record.id,
                  session_usage_update(session.record.tokens_input,
                                       session.record.tokens_output,
                                       session.record.tokens_total,
                                       session.record.context_tokens,
                                       session.record.context_limit,
                                       session.record.model)));
            }

            void emit_title(session_state const& session) {
                if (session.record.title.empty()) {
                    return;
                }
                m_connection.write(
                  session_update(session.record.id,
                                 session_title_update(session.record.title, session.record.title_source)));
            }

            // Derive (or refine) the deterministic title from the submission and
            // the chain facts accumulated so far. A manual rename or an AI title
            // is never overwritten.
            void apply_offline_title(session_state& session, std::string const& text) {
                if (session.record.title_source == "user" || session.record.title_source == "ai") {
                    return;
                }
                std::string title = offline_title(text, session.env, session.chain_facts);
                if (title.empty()) {
                    return;
                }
                if (title == session.record.title && session.record.title_source == "offline") {
                    return;
                }
                session.record.title        = std::move(title);
                session.record.title_source = "offline";
                emit_title(session);
                persist(session);
            }

            // Optional AI title generation, once after the first successful turn
            // when `title_ai` is configured. A manual rename always wins.
            void maybe_ai_title(session_state& session, std::string const& user_text) {
                if (!session.config.title.ai_enabled || session.record.title_ai_attempted) {
                    return;
                }
                if (session.record.title_source == "user") {
                    return;
                }
                session.record.title_ai_attempted = true;

                std::string provider_name = session.config.title.provider;
                std::string model         = session.config.title.model;
                if (provider_name.empty()) {
                    provider_name = session.record.provider;
                    if (provider_name.empty() && session.instance != nullptr) {
                        provider_name = session.instance->info().name;
                    }
                    if (model.empty()) {
                        model = session.record.model;
                    }
                }

                std::string context  = "User request:\n";
                context             += user_text;
                for (auto it = session.record.history.rbegin(); it != session.record.history.rend(); ++it) {
                    if (!it->is_object() || it->value("role", std::string{}) != "assistant") {
                        continue;
                    }
                    std::string const text = it->value("text", std::string{});
                    if (text.empty()) {
                        continue;
                    }
                    context += "\n\nAssistant output:\n";
                    context.append(text.substr(0, 2000));
                    break;
                }

                std::string const title = ai::generate_title(provider_name, model, context);
                if (!title.empty() && session.record.title_source != "user") {
                    session.record.title        = title;
                    session.record.title_source = "ai";
                    emit_title(session);
                }
                persist(session);
            }

            void record_usage(session_state& session, ai::token_usage const& usage) {
                if (usage.empty()) {
                    return;
                }
                session.record.tokens_input  += usage.prompt_tokens;
                session.record.tokens_output += usage.completion_tokens;
                auto const total =
                  usage.total_tokens != 0 ? usage.total_tokens : usage.prompt_tokens + usage.completion_tokens;
                session.record.tokens_total   += total;
                session.record.context_tokens  = usage.prompt_tokens;
                if (session.record.context_limit == 0 && session.cli.context_tokens != 0) {
                    session.record.context_limit = static_cast<std::int64_t>(session.cli.context_tokens);
                }
                emit_usage(session);
            }

            tool_result execute_call(session_state& session, tool_call::call const& call) {
                tool_result result;
                result.call_id = call.id;
                result.name    = call.name;

                try {
                    (void) tool_call::to_argv(call);
                } catch (std::exception const& failure) {
                    result.status        = tool_status::invalid_arguments;
                    result.error_message = failure.what();
                    result.content       = failure.what();
                    return result;
                }

                // The semantic gate: the call is an `(action, resource)` request
                // and the editor's permission request settles an ask. An
                // "always" answer persists a project-scoped grant.
                auto const*         desc = find_tool(call.name);
                permission::request req;
                req.action = std::string(
                  permission::action_for(call.name, desc != nullptr ? desc->permission_action : std::string_view{}));
                req.resources = permission::resources_for(call.name, call.input);
                req.save      = permission::save_for(call.name, call.input);
                req.message   = "allow " + req.action + "?";

                permission::ask_fn const ask =
                  [this, &session, &call](permission::request const&) -> permission::reply {
                    switch (request_permission(session, call)) {
                        case permission_result::allow_once:
                            return {.kind = permission::reply_kind::once, .feedback = {}};
                        case permission_result::allow_always:
                            return {.kind = permission::reply_kind::always, .feedback = {}};
                        case permission_result::reject:
                            return {.kind = permission::reply_kind::reject, .feedback = "rejected by the user"};
                        case permission_result::cancelled:
                            return {.kind = permission::reply_kind::reject, .feedback = "cancelled"};
                    }
                    return {.kind = permission::reply_kind::reject, .feedback = "rejected by the user"};
                };
                auto const persist_grant = [&session](permission::request const& granted) {
                    std::string error;
                    for (auto const& resource : granted.save) {
                        (void)
                          state::permission_save(session.env.working_dir.string(), granted.action, resource, error);
                    }
                };
                auto const denied = [&session, &call, &result](permission::outcome const& verdict) {
                    if (session.cancelled) {
                        result.status        = tool_status::cancelled;
                        result.error_message = "cancelled";
                        result.content       = "cancelled\n";
                    } else {
                        result.status        = tool_status::permission_denied;
                        result.error_message = verdict.feedback.empty() ? "rejected by the user" : verdict.feedback;
                        result.content =
                          result.error_message + ": " + tool_title(call, session.config.cli_description) + "\n";
                    }
                };

                // The workspace boundary comes first, then the action's own rule.
                auto const root       = session.env.git_root.empty() ? session.env.working_dir : session.env.git_root;
                auto const boundaries = permission::external_boundaries_for_call(
                  req.action,
                  call.name,
                  call.input,
                  root,
                  session.env.working_dir);
                if (!boundaries.empty()) {
                    permission::request external;
                    external.action    = "external_directory";
                    external.resources = boundaries;
                    external.save      = boundaries;
                    external.message   = "allow access outside the workspace?";
                    auto const verdict = permission::assert_request(
                      session.permission_policy,
                      external,
                      ask,
                      m_options.yes,
                      persist_grant);
                    if (!verdict.approved) {
                        denied(verdict);
                        return result;
                    }
                }

                auto const verdict =
                  permission::assert_request(session.permission_policy, req, ask, m_options.yes, persist_grant);
                if (!verdict.approved) {
                    denied(verdict);
                    return result;
                }

                std::string const title = tool_title(call, session.config.cli_description);
                m_connection.write(session_update(
                  session.record.id,
                  tool_call_update(call.id, title, call.name, kind_for(call.name), "in_progress", call.input)));
                timeline_tool_start(session, call.id, title, call.name, "in_progress");
                persist(session);

                tool_execute_options run_options;
                run_options.yes               = false;
                run_options.authorized        = true;
                run_options.max_content_bytes = m_options.max_content_bytes;
                run_options.ask_question      = [this, &session](std::vector<question::item> const& items) {
                    return request_question(session, items);
                };
                auto const  tool_start = std::chrono::steady_clock::now();
                tool_result executed;
                {
                    dynamic_scope const scope{*session.current};
                    chain_scope         ui_scope;
                    ui_scope.ui_sink = &session;
                    session.current->set_scope(&ui_scope);
                    executed = execute_tool(call, session.ctx, run_options);
                    session.current->set_scope(nullptr);
                }
                auto const duration_ms = elapsed_ms(tool_start);

                std::string const status = ok(executed) ? "completed" : "failed";
                m_connection.write(session_update(
                  session.record.id,
                  tool_call_status_update(
                    call.id,
                    status,
                    tool_content(executed.content),
                    session.record.agent,
                    duration_ms,
                    json(),
                    executed.folded,
                    to_exit_code(executed.status))));
                timeline_tool_finish(
                  session,
                  call.id,
                  status,
                  executed.content,
                  executed.folded,
                  to_exit_code(executed.status));
                timeline_set_meta(session, "tool", call.id, session.record.agent, duration_ms, json());
                persist(session);

                // Snapshot the facts the turn has accumulated so far, so the
                // timeline records a point after every tool call.
                if (!session.current_turn.empty()) {
                    nlohmann::json delta;
                    delta["set"]   = chain_facts_to_json(session.chain_facts);
                    delta["unset"] = nlohmann::json::array();
                    std::string facts_error;
                    (void) state::set_facts_delta(session.record.id, session.current_turn, delta.dump(), facts_error);
                }
                return executed;
            }

            [[nodiscard]] static std::string chain_script_text(session_state const& session) {
                std::string text;
                for (auto const& line : session.chain_script) {
                    text += line;
                    text += '\n';
                }
                return text;
            }

            // Rebuild the chain-mode state (context, script, last actor) from a
            // durable session record so a resumed session keeps its script.
            void restore_chain(session_state& session) {
                session.chain_context.clear();
                session.chain_script.clear();
                session.last_actor.clear();
                session.last_answer.clear();
                session.chain_facts = chain_facts_from_json(session.record.chain_facts);
                bool turn_acted     = false;
                for (auto const& turn : session.record.history) {
                    if (!turn.is_object()) {
                        continue;
                    }
                    std::string const role = turn.value("role", "");
                    std::string const text = turn.value("text", "");
                    if (role == "user") {
                        session.chain_script.push_back(display_chain_line(text));
                        turn_acted = false;
                        for (auto const& token : tokenize_chain(text)) {
                            if (token.size() > 1 && token.front() == '.') {
                                std::string_view const name(token.data() + 1, token.size() - 1);
                                if (name == "ai.reply" || name == "chat.reply") {
                                    turn_acted = true;
                                } else if (agents::is_agent_prompt_name(name)) {
                                    session.last_actor = std::string(name);
                                    turn_acted         = true;
                                } else if (name == "reply") {
                                    turn_acted = true;
                                }
                            }
                        }
                    } else if (role == "assistant") {
                        session.chain_context = turn.value("context", text);
                        if (turn_acted) {
                            session.last_answer = session.chain_context;
                        }
                    }
                }
            }

            std::string run_chain(session_state& session, std::string const& user_text) {
                // Record the submission before validation/execution so failed or
                // cancelled commands still appear in session history and seed
                // command history on reload.
                std::string const command_line = display_chain_line(user_text);
                append_turn_boundary(session.record, user_text);
                session.record.history.push_back(json{
                  {"role",       "user"},
                  {"text", command_line},
                });
                timeline_push(
                  session,
                  json{
                    { "kind",               "user"},
                    { "text",         command_line},
                    {"agent", session.record.agent},
                });
                persist(session);

                std::vector<std::string> tokens   = tokenize_chain(user_text);
                auto const               is_known = [](std::string_view token) {
                    if (token.size() < 2 || token.front() != '.') {
                        return false;
                    }
                    std::string_view const name = token.substr(1);
                    if (name == "reply") {
                        return true;
                    }
                    return find_tool(name) != nullptr;
                };

                // A message that does not start with a known `.prompt` is a note:
                // it only adds to the context.
                if (tokens.empty() || !is_known(tokens.front())) {
                    tokens.assign({"note", user_text});
                }

                // `.reply` continues the last actor used in this session. It stays
                // in the chain: the `reply` prompt resolves it from the chain scope
                // and turns it into the reply variant (`.ai.reply`/`.chat.reply`).
                // Scan in order so a `.reply` after a new `.ai.*` in the same chain
                // uses that one.
                std::string reply_actor  = session.last_actor;
                std::string reply_answer = session.last_answer;
                bool        acted        = false;
                bool        last_acted   = false;
                bool        has_reply    = false;
                std::string actor        = session.last_actor;
                for (auto const& token : tokens) {
                    if (token.size() <= 1 || token.front() != '.') {
                        continue;
                    }
                    std::string_view const name(token.data() + 1, token.size() - 1);
                    last_acted = false;
                    if (name == "ai.reply" || name == "chat.reply") {
                        acted        = true;
                        last_acted   = true;
                        has_reply    = true;
                        reply_answer = session.last_answer;
                        if (!actor.empty()) {
                            reply_actor = actor;
                        }
                    } else if (agents::is_agent_prompt_name(name)) {
                        acted      = true;
                        last_acted = true;
                        actor      = std::string(name);
                    } else if (name == "reply") {
                        if (actor.empty()) {
                            throw soft_error{"reply: no .ai.* or .chat.* has run in this session yet\n"};
                        }
                        acted        = true;
                        last_acted   = true;
                        has_reply    = true;
                        reply_actor  = actor;
                        reply_answer = session.last_answer;
                    }
                }
                if (!has_reply) {
                    reply_answer.clear();
                }
                std::string first_name;
                if (!tokens.empty()) {
                    first_name = tokens.front();
                    if (first_name.size() > 1 && first_name.front() == '.') {
                        first_name.erase(0, 1);
                    }
                }
                bool const plain_output = first_name == "cli";

                std::string const previous = session.chain_context;
                std::string       output;
                std::string       errors;
                std::string const message_id           = "msg_" + ai::uuid4();
                std::string const thought_id           = "thought_" + ai::uuid4();
                std::string const output_id            = "msg_" + ai::uuid4();
                bool const        stream_chain_output  = !acted && first_name != "note";
                std::size_t       sent                 = 0;
                bool              prefix_resolved      = previous.empty();
                bool              starts_with_previous = false;
                bool              output_started       = false;
                bool              folded_sent          = false;
                bool              step_folded          = false;

                // Forward a non-actor chain step's output as it arrives, using
                // the same delta rule as the final update: drop the prior
                // context prefix once it resolves, then leading newlines.
                auto flush_chain_output = [&](bool const final) {
                    if (!stream_chain_output) {
                        return;
                    }
                    if (!prefix_resolved) {
                        std::size_t const common = std::min(output.size(), previous.size());
                        if (output.compare(0, common, previous, 0, common) != 0) {
                            prefix_resolved      = true;
                            starts_with_previous = false;
                        } else if (output.size() >= previous.size()) {
                            prefix_resolved      = true;
                            starts_with_previous = true;
                        } else if (final) {
                            prefix_resolved      = true;
                            starts_with_previous = false;
                        } else {
                            return;
                        }
                    }
                    std::size_t start = starts_with_previous ? previous.size() : 0;
                    while (start < output.size() && (output.at(start) == '\n' || output.at(start) == '\r')) {
                        ++start;
                    }
                    sent = std::max(sent, start);
                    if (output.size() <= sent) {
                        return;
                    }
                    std::string_view const piece(output.data() + sent, output.size() - sent);
                    sent           = output.size();
                    output_started = true;
                    if (step_folded) {
                        folded_sent = true;
                    }
                    if (plain_output) {
                        json data{
                          { "text", std::string(piece)},
                          {"plain",               true},
                        };
                        if (step_folded) {
                            data["folded"] = true;
                        }
                        m_connection.write(
                          session_update(session.record.id,
                                         component_update("cli", data, json::object(), output_id, true)));
                        timeline_component_append(session, "cli", output_id, data);
                    } else {
                        m_connection.write(
                          session_update(session.record.id,
                                         chain_output_update(piece, plain_output, output_id, step_folded)));
                    }
                };

                auto const on_stdout = [&](std::string_view chunk) {
                    output.append(chunk);
                    if (acted) {
                        m_connection.write(session_update(session.record.id, agent_message_update(chunk, message_id)));
                    } else {
                        flush_chain_output(false);
                    }
                };

                // The child reports each tool call over the same socketpair. Map
                // its per-answer ids to editor-unique ids so a later turn's
                // `call_0` updates its own entry instead of an older one.
                std::unordered_map<std::string, std::string>                           tool_ids;
                std::unordered_map<std::string, std::chrono::steady_clock::time_point> tool_starts;
                ai::token_usage                                                        step_usage;
                std::string                                                            step_model;
                auto const                                                             on_progress =
                  [this,
                   &session,
                   &tool_ids,
                   &tool_starts,
                   &step_usage,
                   &step_model,
                   &step_folded,
                   &stream_chain_output,
                   &output_started,
                   &folded_sent,
                   &output_id,
                   plain_output,
                   thought_id](progress_event const& event) {
                      std::visit(
                        [&](auto const& payload) {
                            using event_type = std::decay_t<decltype(payload)>;
                            if constexpr (std::is_same_v<event_type, thinking_event>) {
                                if (!payload.text.empty()) {
                                    json data{
                                      {"text", payload.text}
                                    };
                                    m_connection.write(session_update(
                                      session.record.id,
                                      component_update("thinking", data, json::object(), thought_id, true)));
                                    timeline_component_append(session, "thinking", thought_id, data);
                                }
                            } else if constexpr (std::is_same_v<event_type, model_event>) {
                                if (!payload.model.empty()) {
                                    step_model           = payload.model;
                                    session.record.model = payload.model;
                                    emit_usage(session);
                                    persist(session);
                                }
                            } else if constexpr (std::is_same_v<event_type, agent_selected_event>) {
                                if (!payload.name.empty()) {
                                    session.record.agent      = payload.name;
                                    session.permission_policy = build_session_policy(session.env);
                                    persist(session);
                                    m_connection.write(
                                      session_update(session.record.id, agent_changed_update(payload.name)));
                                }
                            } else if constexpr (std::is_same_v<event_type, usage_event>) {
                                auto const usage = ai::parse_token_usage(payload.data);
                                if (!usage.empty()) {
                                    step_usage.add(usage);
                                    record_usage(session, usage);
                                }
                            } else if constexpr (std::is_same_v<event_type, tool_start_event>) {
                                std::string const tool_id    = "chain_" + ai::uuid4();
                                tool_ids[payload.call_id]    = tool_id;
                                tool_starts[payload.call_id] = std::chrono::steady_clock::now();
                                std::string const title      = payload.title.empty() ? payload.name : payload.title;
                                m_connection.write(session_update(
                                  session.record.id,
                                  tool_call_update(tool_id,
                                                   title,
                                                   payload.name,
                                                   kind_for(payload.name),
                                                   "in_progress",
                                                   payload.input)));
                                timeline_tool_start(session, tool_id, title, payload.name, "in_progress");
                                persist(session);
                            } else if constexpr (std::is_same_v<event_type, tool_end_event>) {
                                auto const        found = tool_ids.find(payload.call_id);
                                std::string const tool_id =
                                  found != tool_ids.end() ? found->second : "chain_" + ai::uuid4();
                                std::string const status      = payload.succeeded ? "completed" : "failed";
                                std::int64_t      duration_ms = 0;
                                if (auto const start = tool_starts.find(payload.call_id); start != tool_starts.end()) {
                                    duration_ms = elapsed_ms(start->second);
                                    tool_starts.erase(start);
                                }
                                m_connection.write(session_update(
                                  session.record.id,
                                  tool_call_status_update(
                                    tool_id,
                                    status,
                                    tool_content(payload.output),
                                    session.record.agent,
                                    duration_ms,
                                    json(),
                                    payload.folded,
                                    payload.exit_code)));
                                timeline_tool_finish(
                                  session,
                                  tool_id,
                                  status,
                                  payload.output,
                                  payload.folded,
                                  payload.exit_code);
                                timeline_set_meta(session, "tool", tool_id, session.record.agent, duration_ms, json());
                                persist(session);
                            } else if constexpr (std::is_same_v<event_type, output_folded_event>) {
                                step_folded = step_folded || payload.folded;
                                if (step_folded && stream_chain_output && output_started && !folded_sent) {
                                    folded_sent = true;
                                    if (plain_output) {
                                        json data{
                                          {  "text",   ""},
                                          {"folded", true}
                                        };
                                        m_connection.write(session_update(
                                          session.record.id,
                                          component_update("cli", data, json::object(), output_id, true)));
                                        timeline_component_append(session, "cli", output_id, data);
                                    } else {
                                        m_connection.write(
                                          session_update(session.record.id,
                                                         chain_output_update({}, plain_output, output_id, true)));
                                    }
                                }
                            }
                        },
                        event);
                  };

                chain_scope scope;
                scope.session_id    = session.record.id;
                scope.reply_actor   = reply_actor;
                scope.reply_answer  = reply_answer;
                scope.should_cancel = [this, &session] {
                    return poll_cancel(session);
                };
                scope.permission_ask = [this, &session](permission::request const& req) -> permission::reply {
                    tool_call::call call;
                    call.id                 = "ask";
                    call.name               = req.action.empty() ? "tool" : req.action;
                    call.input              = json::object();
                    call.input["resources"] = req.resources;
                    switch (request_permission(session, call, req.message)) {
                        case permission_result::allow_once:
                            return {.kind = permission::reply_kind::once, .feedback = {}};
                        case permission_result::allow_always:
                            return {.kind = permission::reply_kind::always, .feedback = {}};
                        case permission_result::reject:
                            return {.kind = permission::reply_kind::reject, .feedback = "rejected by the user"};
                        case permission_result::cancelled:
                            return {.kind = permission::reply_kind::reject, .feedback = "cancelled"};
                    }
                    return {.kind = permission::reply_kind::reject, .feedback = "rejected by the user"};
                };
                scope.question_ask = [this, &session](std::vector<question::item> const& items) {
                    return request_question(session, items);
                };
                scope.on_always = [&session](permission::request const& granted) {
                    std::string error;
                    for (auto const& resource : granted.save) {
                        (void)
                          state::permission_save(session.env.working_dir.string(), granted.action, resource, error);
                    }
                };
                scope.on_progress = on_progress;
                scope.ui_sink     = &session;

                auto const    step_start = std::chrono::steady_clock::now();
                chain_request request;
                request.program             = fs::self_binary();
                request.tokens              = tokens;
                request.stdin_text          = previous;
                request.has_stdin           = true;
                request.inherited_facts     = session.chain_facts;
                request.scope               = &scope;
                request.output.write_stdout = on_stdout;
                request.output.write_stderr = [&errors](std::string_view chunk) {
                    errors.append(chunk);
                };
                request.output.copy_clipboard = [](std::string_view) {};
                auto const  result            = dana::run_chain(std::move(request));
                int const   status            = result.exit_code;
                facts const next_facts        = result.effective_facts;
                if (session.cancelled || result.cancelled) {
                    session.cancelled = true;
                    persist(session);
                    return "cancelled";
                }
                if (status != 0) {
                    std::string message = errors;
                    if (message.empty()) {
                        message = "prompt exited with status " + std::to_string(status);
                    }
                    throw soft_error{message};
                }
                auto const step_duration_ms = elapsed_ms(step_start);
                auto const step_usage_json  = usage_payload(step_usage);
                merge_chain_facts(session.chain_facts, next_facts);
                session.chain_context = output;
                session.chain_script.push_back(command_line);
                if (!actor.empty()) {
                    session.last_actor = actor;
                }
                if (acted && last_acted) {
                    session.last_answer = output;
                }

                // The TUI shows the script it has built and the newly added
                // context (the delta, so prior context is not repeated).
                m_connection.write(session_update(session.record.id, chain_script_update(chain_script_text(session))));

                std::string delta = output;
                if (output.starts_with(previous)) {
                    delta = output.substr(previous.size());
                }
                while (!delta.empty() && (delta.front() == '\n' || delta.front() == '\r')) {
                    delta.erase(0, 1);
                }
                flush_chain_output(true);
                if (!acted && !delta.empty()) {
                    // A note's delta is just the text the user typed, so it stays
                    // silent. Any other non-actor prompt (`.cli`, `.list`, ...)
                    // produced real output the client should show.
                    if (first_name == "note") {
                        m_connection.write(session_update(session.record.id, chain_context_update(delta)));
                    } else {
                        if (stream_chain_output && output_started && step_folded && !folded_sent) {
                            folded_sent = true;
                            if (plain_output) {
                                json data{
                                  {  "text",   ""},
                                  {"folded", true}
                                };
                                m_connection.write(
                                  session_update(session.record.id,
                                                 component_update("cli", data, json::object(), output_id, true)));
                                timeline_component_append(session, "cli", output_id, data);
                            } else {
                                m_connection.write(
                                  session_update(session.record.id,
                                                 chain_output_update({}, plain_output, output_id, true)));
                            }
                        }
                        m_connection.write(session_update(
                          session.record.id,
                          message_meta_update(output_id,
                                              session.record.agent,
                                              step_duration_ms,
                                              step_usage_json,
                                              step_model)));
                    }
                }

                // Store the delta for display and the full context for replay, so
                // reloading a chain session shows each turn's new output instead
                // of the whole accumulated context again.
                std::string kind = "output";
                if (acted) {
                    kind = "assistant";
                } else if (first_name == "note") {
                    kind = "context";
                }
                session.record.history.push_back(json{
                  {   "role", "assistant"},
                  {   "text",       delta},
                  {   "kind",        kind},
                  {"context",      output},
                });
                if (kind == "context") {
                    // Notes are already shown as the user's message.
                } else if (kind == "output") {
                    json entry{
                      {      "kind",             "output"},
                      {      "text",                delta},
                      {        "id",            output_id},
                      {     "agent", session.record.agent},
                      {"durationMs",     step_duration_ms},
                    };
                    if (plain_output) {
                        entry["plain"] = true;
                    }
                    if (step_folded) {
                        entry["folded"] = true;
                    }
                    if (!step_model.empty()) {
                        entry["model"] = step_model;
                    }
                    if (step_usage_json.is_object() && !step_usage_json.empty()) {
                        entry["usage"] = step_usage_json;
                    }
                    timeline_push(session, std::move(entry));
                } else if (!delta.empty()) {
                    m_connection.write(session_update(
                      session.record.id,
                      message_meta_update(message_id,
                                          session.record.agent,
                                          step_duration_ms,
                                          step_usage_json,
                                          step_model)));
                    json entry{
                      {      "kind",          "assistant"},
                      {      "text",                delta},
                      {        "id",           message_id},
                      {     "agent", session.record.agent},
                      {"durationMs",     step_duration_ms},
                    };
                    if (!step_model.empty()) {
                        entry["model"] = step_model;
                    }
                    if (step_usage_json.is_object() && !step_usage_json.empty()) {
                        entry["usage"] = step_usage_json;
                    }
                    timeline_push(session, std::move(entry));
                }
                persist(session);
                return "end_turn";
            }

            std::string run_prompt(session_state& session, std::string const& user_text) {
                append_turn_boundary(session.record, user_text);
                timeline_push(
                  session,
                  json{
                    { "kind",               "user"},
                    { "text",            user_text},
                    {"agent", session.record.agent},
                });
                persist(session);
                bool const        resumed = !session.record.history.empty() || !session.record.messages.empty();
                std::string const initial = initial_message(session, user_text, resumed);
                std::string const turn_id = begin_chat_turn(session.record.id, user_text, session.record.agent);
                session.current_turn      = turn_id;

                agents::loop_options loop;
                bool const           native_transport = session.chat->native_tools();
                bool const           plain            = session.record.agent == "plain";
                if (m_options.max_turns_set) {
                    loop.max_turns = m_options.max_turns;
                } else if (plain) {
                    loop.max_turns = 1;
                } else {
                    loop.max_turns = native_transport ? 0 : kChatMaxTurns;
                }
                ai::session::match const empty_match;
                loop.summarize =
                  native_transport
                    ? ai::make_summarizer(
                        *session.instance,
                        empty_match,
                        session.chat->model(),
                        session.cli.context_tokens,
                        session.cli.reserved_completion)
                    : std::function<std::string(std::string_view)>{};
                loop.context_tokens      = session.cli.context_tokens;
                loop.reserved_completion = session.cli.reserved_completion;
                loop.focus               = session.cli.focus;
                loop.tool_result_prefix =
                  "Continue the task: emit the next tool call, or answer without one when done.\n"
                  "Do not repeat a call whose result is already shown.\n\n";

                agents::loop_io io;
                io.status = [](std::string_view) {};
                io.turn   = [&](std::string_view prompt) {
                    // One unique message id per model turn. It must be unique
                    // across prompts too, or clients merge distinct replies.
                    std::string const message_id = "msg_" + ai::uuid4();
                    if (poll_cancel(session)) {
                        ai::turn_result cancelled;
                        cancelled.status = 130;
                        return cancelled;
                    }
                    auto turn_options            = ai::make_turn_options(session.cli, *session.chat);
                    turn_options.summarize       = loop.summarize;
                    std::string const thought_id = "thought_" + ai::uuid4();
                    turn_options.cancel          = [this, &session] {
                        return poll_cancel(session);
                    };
                    turn_options.on_event = [this, &session, thought_id](ai::stream_event const& event) {
                        if (event.kind == ai::event_kind::thinking && !event.text.empty()) {
                            json data{
                              {"text", event.text}
                            };
                            m_connection.write(
                              session_update(session.record.id,
                                             component_update("thinking", data, json::object(), thought_id, true)));
                            timeline_component_append(session, "thinking", thought_id, data);
                        }
                    };
                    auto const turn_start = std::chrono::steady_clock::now();
                    auto const out        = [](std::string_view) {};
                    auto const err        = [](std::string_view) {};
                    auto       result = ai::run_turn(*session.chat, *session.instance, prompt, turn_options, out, err);
                    auto const duration_ms = elapsed_ms(turn_start);
                    auto const usage_json  = usage_payload(result.usage);
                    if (!result.usage.empty()) {
                        record_usage(session, result.usage);
                    }
                    // Text-mode answers embed the tool call as JSON; show only
                    // the prose here. The structured tool entry carries the call
                    // and its result, matching the API/opencode presentation.
                    auto const prose = tool_call::replace_calls(result.answer, {});
                    if (!prose.empty()) {
                        m_connection.write(session_update(session.record.id, agent_message_update(prose, message_id)));
                        timeline_append_text(session, "assistant", message_id, prose);
                        m_connection.write(session_update(
                          session.record.id,
                          message_meta_update(message_id,
                                              session.record.agent,
                                              duration_ms,
                                              usage_json,
                                              session.record.model)));
                        timeline_set_meta(
                          session,
                          "assistant",
                          message_id,
                          session.record.agent,
                          duration_ms,
                          usage_json,
                          session.record.model);
                    }
                    persist(session);
                    return result;
                };
                io.after_turn = [&session] {
                    persist(session);
                };
                io.run_native_tools = [&](std::vector<ai::native_call> const& calls) -> std::optional<std::string> {
                    if (plain || calls.empty()) {
                        return std::nullopt;
                    }
                    std::string                          blocks;
                    std::vector<ai::tool_result_message> results;
                    for (auto const& native : calls) {
                        if (poll_cancel(session)) {
                            return std::nullopt;
                        }
                        tool_call::call call;
                        call.id     = native.id;
                        call.name   = native.name;
                        call.input  = native.arguments;
                        call.source = tool_call::call_source::native;
                        tool_call::take_annotation(call);
                        tool_result const result = execute_call(session, call);
                        if (session.cancelled) {
                            return std::nullopt;
                        }
                        results.push_back({.call_id = native.id, .content = result.content});
                        text::append_block(
                          blocks,
                          tool_call::format_result(call, result.content, to_exit_code(result.status), ok(result)));
                    }
                    session.chat->append_tool_results(results);
                    return blocks;
                };
                io.run_tools = [&](std::string_view answer) -> std::optional<std::string> {
                    auto const calls = tool_call::extract(answer);
                    if (plain || calls.empty()) {
                        return std::nullopt;
                    }
                    std::string blocks;
                    for (auto const& call : calls) {
                        if (poll_cancel(session)) {
                            return std::nullopt;
                        }
                        tool_result const result = execute_call(session, call);
                        if (session.cancelled) {
                            return std::nullopt;
                        }
                        text::append_block(
                          blocks,
                          tool_call::format_result(call, result.content, to_exit_code(result.status), ok(result)));
                    }
                    return blocks;
                };

                io.set_final_step = [&session](bool final) {
                    if (session.native && session.chat != nullptr) {
                        session.chat->set_tool_choice(final ? "none" : "");
                    }
                };

                auto const  result = sync_wait(agents::run_turn_driver(initial, std::move(loop), std::move(io)));
                std::string reason;
                int         exit_code = 0;
                if (session.cancelled) {
                    reason    = "cancelled";
                    exit_code = 130;
                } else if (result.exhausted) {
                    reason = "max_turn_requests";
                } else if (result.status != 0) {
                    reason    = "refusal";
                    exit_code = result.status;
                } else {
                    reason = "end_turn";
                }
                finish_chat_turn(turn_id, exit_code);
                session.current_turn.clear();
                return reason;
            }

            agent_options                                                   m_options;
            stdio_connection                                                m_connection;
            std::unordered_map<std::string, std::unique_ptr<session_state>> m_sessions;
            bool                                                            m_initialized     = false;
            std::int64_t                                                    m_next_request_id = 1;
        };

        [[nodiscard]] std::size_t parse_size(std::string_view value, std::size_t fallback) {
            std::size_t parsed   = 0;
            auto const [ptr, ec] = std::from_chars(value.data(), value.data() + value.size(), parsed);
            if (ec != std::errc{} || ptr != value.data() + value.size()) {
                return fallback;
            }
            return parsed;
        }

    } // namespace

    int run_stdio_agent(int argc, char** argv) {
        // `--acp-agent` returns before the dispatcher registers the generated
        // `.ai.<provider>.<agent>` names, but chain mode resolves them by name.
        // Register them here so a chain child is not mistaken for a note.
        agents::register_agent_prompts();

        agent_options options;
        bool          forward = false;
        // Skip the `--acp-agent` mode flag itself; it is consumed by the
        // dispatcher and must never reach the provider.
        int start             = 1;
        if (argc > 1 && std::string_view(argv[1]) == "--acp-agent") {
            start = 2;
        }
        for (int index = start; index < argc; ++index) {
            std::string_view const arg = argv[index];
            if (forward) {
                options.provider_args.emplace_back(arg);
                continue;
            }
            if (arg == "--") {
                forward = true;
                continue;
            }
            if (arg == "--yes") {
                options.yes = true;
                continue;
            }
            if (arg == "--echo") {
                options.echo = true;
                continue;
            }
            if (arg == "--chain") {
                options.chain = true;
                continue;
            }
            if (arg == "--provider" && index + 1 < argc) {
                options.provider = argv[++index];
                continue;
            }
            if (arg.starts_with("--provider=")) {
                options.provider = std::string(arg.substr(std::string_view{"--provider="}.size()));
                continue;
            }
            if (arg == "--agent" && index + 1 < argc) {
                options.agent = argv[++index];
                continue;
            }
            if (arg.starts_with("--agent=")) {
                options.agent = std::string(arg.substr(std::string_view{"--agent="}.size()));
                continue;
            }
            if (arg == "--max-turns" && index + 1 < argc) {
                options.max_turns     = static_cast<int>(parse_size(argv[++index], 25));
                options.max_turns_set = true;
                continue;
            }
            if (arg.starts_with("--max-turns=")) {
                options.max_turns =
                  static_cast<int>(parse_size(arg.substr(std::string_view{"--max-turns="}.size()), 25));
                options.max_turns_set = true;
                continue;
            }
            if (arg == "--max-content-bytes" && index + 1 < argc) {
                options.max_content_bytes = parse_size(argv[++index], options.max_content_bytes);
                continue;
            }
            if (arg.starts_with("--max-content-bytes=")) {
                options.max_content_bytes =
                  parse_size(arg.substr(std::string_view{"--max-content-bytes="}.size()), options.max_content_bytes);
                continue;
            }
            // Unknown flags are provider arguments; this keeps the entry point
            // usable as `--acp-agent -m model --base-url …` without `--`.
            options.provider_args.emplace_back(arg);
        }

        server instance(std::move(options));
        return instance.run();
    }

} // namespace dana::acp
