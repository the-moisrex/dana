#include "agent.hpp"

#include "../agents/agent_flags.hpp"
#include "../agents/naming.hpp"
#include "../agents/nodes.hpp"
#include "../agents/turn_driver.hpp"
#include "../ai/cli.hpp"
#include "../ai/session.hpp"
#include "../ai/sink_session.hpp"
#include "../ai/uuid.hpp"
#include "../core/env.hpp"
#include "../core/environment.hpp"
#include "../core/fs.hpp"
#include "../core/state.hpp"
#include "../core/strings.hpp"
#include "../runtime/basic_context.hpp"
#include "../runtime/catalog_context.hpp"
#include "../runtime/embed.hpp"
#include "../runtime/errors.hpp"
#include "../runtime/facts.hpp"
#include "../runtime/permission.hpp"
#include "../runtime/policy.hpp"
#include "../runtime/question.hpp"
#include "../runtime/stage.hpp"
#include "../runtime/tool_call.hpp"
#include "../runtime/tool_exec.hpp"
#include "../runtime/tool_registry.hpp"
#include "../runtime/tool_result.hpp"
#include "protocol.hpp"
#include "session.hpp"

#include <array>
#include <cctype>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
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
#include <unistd.h>
#include <unordered_map>
#include <utility>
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
            turn.finished     = false;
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
            turn->finished     = true;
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
                    pollfd    descriptor{m_in, POLLIN, 0};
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
                    char    buffer[8192];
                    ssize_t count = ::read(m_in, buffer, sizeof(buffer));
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
                grants.push_back({entry.action, entry.resource, permission::effect::allow});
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

        struct session_state {
            session_state(environment base, std::filesystem::path cwd, agent_options const& settings)
              : env(session_environment(std::move(base), cwd)),
                engine(env),
                options(&settings) {
                record.cwd        = std::move(cwd);
                permission_policy = build_session_policy(env);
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
            std::unique_ptr<ai::conversation> chat;
            ai::provider*                     instance = nullptr;
            ai::cli_options                   cli;
            bool                              native    = false;
            bool                              cancelled = false;

            // Chain mode state: the accumulated context, the prompt script the
            // user has built, the last `.ai.*`/`.chat.*` that acted, and the
            // answer it produced (so `.reply` can send only the new text).
            std::string              chain_context;
            std::vector<std::string> chain_script;
            std::string              last_actor;
            std::string              last_answer;
            // Facts a later submission needs to continue the chain (currently
            // the `.spp` symbol list and the ranges it emitted). Each chain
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
                   }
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
          bool             folded = false) {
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
            session.record.timeline.push_back(std::move(entry));
        }

        [[nodiscard]] std::int64_t elapsed_ms(std::chrono::steady_clock::time_point start) {
            return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start)
              .count();
        }

        [[nodiscard]] json usage_payload(ai::token_usage const& usage) {
            if (usage.empty()) {
                return json();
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

        [[nodiscard]] std::string tool_title(tool_call::call const& call) {
            try {
                return tool_call::describe(call);
            } catch (std::exception const&) {
                return call.name;
            }
        }

        // Split composer text into chain tokens: whitespace separated, with
        // single/double quotes and backslash escapes inside double quotes.
        [[nodiscard]] std::vector<std::string> tokenize_chain(std::string_view text) {
            std::vector<std::string> tokens;
            std::string              current;
            bool                     in_single = false;
            bool                     in_double = false;
            bool                     escaped   = false;
            bool                     have      = false;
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
                if (!in_single && !in_double && std::isspace(static_cast<std::uint8_t>(c)) != 0) {
                    if (have) {
                        tokens.push_back(std::move(current));
                        current.clear();
                        have = false;
                    }
                    continue;
                }
                current += c;
                have     = true;
            }
            if (have) {
                tokens.push_back(std::move(current));
            }
            return tokens;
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

        // Run `prompt <tokens>` with `stdin_text` on stdin, streaming stdout to
        // `on_stdout` and collecting stderr. Returns the child's exit status.
        // `reply_actor` is exported as `DANA_REPLY_ACTOR` and `reply_answer` as a
        // `DANA_REPLY_ANSWER_FILE` path, so a `.reply` token can resolve the last
        // `.ai.*`/`.chat.*` used in this session and drop its old answer.
        int run_chain_process(
          std::vector<std::string> const&                             tokens,
          std::string const&                                          stdin_text,
          std::string const&                                          reply_actor,
          std::string const&                                          reply_answer,
          std::string const&                                          active_agent,
          facts const&                                                facts_in,
          facts&                                                      facts_out,
          std::string const&                                          session_id,
          std::function<nlohmann::json(nlohmann::json const&)> const& on_ask,
          std::function<void(nlohmann::json const&)> const&           on_progress,
          std::function<void(std::string_view)> const&                on_stdout,
          std::function<bool()> const&                                should_cancel,
          std::string&                                                stderr_text) {
            // A large context would block a pipe, so stage stdin in an unlinked
            // temp file and hand the child the fd.
            char      tmpl[]   = "/tmp/dana-chain-XXXXXX";
            int const input_fd = ::mkstemp(tmpl);
            if (input_fd < 0) {
                stderr_text = "chain: could not create a temporary file";
                return -1;
            }
            ::unlink(tmpl);
            std::size_t written = 0;
            while (written < stdin_text.size()) {
                ssize_t const n = ::write(input_fd, stdin_text.data() + written, stdin_text.size() - written);
                if (n < 0) {
                    if (errno == EINTR) {
                        continue;
                    }
                    break;
                }
                written += static_cast<std::size_t>(n);
            }
            (void) ::lseek(input_fd, 0, SEEK_SET);

            // The previous answer can be large, so stage it in a file as well and
            // pass the path: an env var would hit the per-string execve limit.
            std::string answer_path;
            if (!reply_answer.empty()) {
                char      atmpl[]   = "/tmp/dana-reply-XXXXXX";
                int const answer_fd = ::mkstemp(atmpl);
                if (answer_fd >= 0) {
                    std::size_t offset = 0;
                    while (offset < reply_answer.size()) {
                        ssize_t const n =
                          ::write(answer_fd, reply_answer.data() + offset, reply_answer.size() - offset);
                        if (n < 0) {
                            if (errno == EINTR) {
                                continue;
                            }
                            break;
                        }
                        offset += static_cast<std::size_t>(n);
                    }
                    ::close(answer_fd);
                    answer_path = atmpl;
                }
            }

            // Facts cross the process boundary through temp files: the child
            // reads a seed file and writes the effective facts back out.
            std::string facts_in_path;
            if (!facts_in.empty()) {
                char      ftempl[] = "/tmp/dana-facts-in-XXXXXX";
                int const facts_fd = ::mkstemp(ftempl);
                if (facts_fd >= 0) {
                    std::string const blob   = facts_in.encode();
                    std::size_t       offset = 0;
                    while (offset < blob.size()) {
                        ssize_t const n = ::write(facts_fd, blob.data() + offset, blob.size() - offset);
                        if (n < 0) {
                            if (errno == EINTR) {
                                continue;
                            }
                            break;
                        }
                        offset += static_cast<std::size_t>(n);
                    }
                    ::close(facts_fd);
                    facts_in_path = ftempl;
                }
            }
            std::string facts_out_path;
            {
                char      ftempl[] = "/tmp/dana-facts-out-XXXXXX";
                int const facts_fd = ::mkstemp(ftempl);
                if (facts_fd >= 0) {
                    ::close(facts_fd);
                    facts_out_path = ftempl;
                }
            }

            int out_pipe[2] = {-1, -1};
            int err_pipe[2] = {-1, -1};
            if (::pipe(out_pipe) != 0 || ::pipe(err_pipe) != 0) {
                ::close(input_fd);
                if (!answer_path.empty()) {
                    ::unlink(answer_path.c_str());
                }
                if (!facts_in_path.empty()) {
                    ::unlink(facts_in_path.c_str());
                }
                if (!facts_out_path.empty()) {
                    ::unlink(facts_out_path.c_str());
                }
                stderr_text = std::string("chain: pipe: ") + std::strerror(errno);
                return -1;
            }

            // Interactive prompts (permission/question) travel back over a
            // socketpair: the child sends a JSON line, the parent forwards it to
            // the editor and writes the answer back. Without a handler the child
            // keeps its TTY fallback.
            int ask_fds[2] = {-1, -1};
            if (on_ask) {
                if (::socketpair(AF_UNIX, SOCK_STREAM, 0, ask_fds) != 0) {
                    ask_fds[0] = -1;
                    ask_fds[1] = -1;
                }
            }

            pid_t const pid = ::fork();
            if (pid < 0) {
                if (ask_fds[0] >= 0) {
                    ::close(ask_fds[0]);
                }
                if (ask_fds[1] >= 0) {
                    ::close(ask_fds[1]);
                }
                ::close(input_fd);
                if (!answer_path.empty()) {
                    ::unlink(answer_path.c_str());
                }
                if (!facts_in_path.empty()) {
                    ::unlink(facts_in_path.c_str());
                }
                if (!facts_out_path.empty()) {
                    ::unlink(facts_out_path.c_str());
                }
                ::close(out_pipe[0]);
                ::close(out_pipe[1]);
                ::close(err_pipe[0]);
                ::close(err_pipe[1]);
                stderr_text = std::string("chain: fork: ") + std::strerror(errno);
                return -1;
            }
            if (pid == 0) {
                ::dup2(input_fd, STDIN_FILENO);
                ::dup2(out_pipe[1], STDOUT_FILENO);
                ::dup2(err_pipe[1], STDERR_FILENO);
                ::close(input_fd);
                ::close(out_pipe[0]);
                ::close(out_pipe[1]);
                ::close(err_pipe[0]);
                ::close(err_pipe[1]);

                if (ask_fds[1] >= 0) {
                    ::close(ask_fds[0]);
                    env::set("DANA_ASK_FD", std::to_string(ask_fds[1]));
                }

                if (!reply_actor.empty()) {
                    env::set("DANA_REPLY_ACTOR", reply_actor);
                }
                if (!answer_path.empty()) {
                    env::set("DANA_REPLY_ANSWER_FILE", answer_path);
                }
                if (!active_agent.empty()) {
                    env::set(agents::kActiveAgentEnv, active_agent);
                } else {
                    env::unset(agents::kActiveAgentEnv);
                }
                if (!facts_in_path.empty()) {
                    env::set("DANA_CHAIN_FACTS_IN", facts_in_path);
                }
                if (!facts_out_path.empty()) {
                    env::set("DANA_CHAIN_FACTS_OUT", facts_out_path);
                }
                if (!session_id.empty()) {
                    env::set("PROMPT_SESSION", session_id);
                }

                std::vector<std::string> storage;
                storage.reserve(tokens.size() + 1);
                storage.emplace_back(fs::self_binary());
                storage.insert(storage.end(), tokens.begin(), tokens.end());
                std::vector<char*> argv;
                argv.reserve(storage.size() + 1);
                for (auto& argument : storage) {
                    argv.push_back(argument.data());
                }
                argv.push_back(nullptr);
                ::execvp(argv.front(), argv.data());
                // Report why the chain could not start: without this the parent
                // only sees an opaque "exited with status 127".
                int const         exec_error = errno;
                std::string const reason     = std::system_category().message(exec_error);
                std::string const message =
                  std::string("prompt: could not exec ") + storage.front() + ": " + reason + "\n";
                std::string_view remaining(message);
                while (!remaining.empty()) {
                    ssize_t const count = ::write(STDERR_FILENO, remaining.data(), remaining.size());
                    if (count < 0) {
                        if (errno == EINTR) {
                            continue;
                        }
                        break;
                    }
                    remaining.remove_prefix(static_cast<std::size_t>(count));
                }
                ::_exit(127);
            }

            ::close(input_fd);
            ::close(out_pipe[1]);
            ::close(err_pipe[1]);
            if (ask_fds[1] >= 0) {
                ::close(ask_fds[1]);
                ask_fds[1] = -1;
            }

            pollfd fds[3] = {
              {out_pipe[0], POLLIN, 0},
              {err_pipe[0], POLLIN, 0},
              { ask_fds[0], POLLIN, 0}
            };
            int         open_count = 2;
            char        buffer[4096];
            std::string ask_buffer;
            // The child's stdout/stderr reaching EOF means it has finished (or is
            // finishing), so stop watching the ask channel then. Its peer may
            // outlive the child in a sanitizer helper, and polling it forever
            // would hang the turn.
            bool cancelled = false;
            while (open_count > 0) {
                if (should_cancel && should_cancel()) {
                    cancelled = true;
                    break;
                }
                int const ready = ::poll(fds, 3, 50);
                if (ready < 0) {
                    if (errno == EINTR) {
                        continue;
                    }
                    break;
                }
                if (ready == 0) {
                    continue;
                }
                for (int i = 0; i < 3; ++i) {
                    if (fds[i].fd < 0 || (fds[i].revents & (POLLIN | POLLHUP | POLLERR)) == 0) {
                        continue;
                    }
                    ssize_t const n = ::read(fds[i].fd, buffer, sizeof(buffer));
                    if (i == 2) {
                        // The child's ask channel: answer each complete line.
                        if (n > 0) {
                            ask_buffer.append(buffer, static_cast<std::size_t>(n));
                            std::size_t newline = 0;
                            while ((newline = ask_buffer.find('\n')) != std::string::npos) {
                                std::string const line = ask_buffer.substr(0, newline);
                                ask_buffer.erase(0, newline + 1);
                                auto const request = nlohmann::json::parse(line, nullptr, false);
                                if (request.is_discarded() || !request.is_object()) {
                                    continue;
                                }
                                // Progress is one-way: the editor renders it and
                                // the child never waits for a reply.
                                if (request.value("kind", std::string{}) == "progress") {
                                    if (on_progress) {
                                        on_progress(request);
                                    }
                                    continue;
                                }
                                nlohmann::json const response = on_ask(request);
                                std::string          payload  = response.dump();
                                payload.push_back('\n');
                                std::size_t sent = 0;
                                while (sent < payload.size()) {
                                    ssize_t const count =
                                      ::write(fds[2].fd, payload.data() + sent, payload.size() - sent);
                                    if (count < 0) {
                                        if (errno == EINTR) {
                                            continue;
                                        }
                                        break;
                                    }
                                    if (count == 0) {
                                        break;
                                    }
                                    sent += static_cast<std::size_t>(count);
                                }
                            }
                        } else if (n == 0 || (errno != EINTR && errno != EAGAIN)) {
                            ::close(fds[2].fd);
                            fds[2].fd = -1;
                        }
                        continue;
                    }
                    if (n > 0) {
                        if (i == 0) {
                            on_stdout(std::string_view(buffer, static_cast<std::size_t>(n)));
                        } else {
                            stderr_text.append(buffer, static_cast<std::size_t>(n));
                        }
                    } else if (n == 0 || (errno != EINTR && errno != EAGAIN)) {
                        ::close(fds[i].fd);
                        fds[i].fd = -1;
                        --open_count;
                    }
                }
            }

            for (int i = 0; i < 3; ++i) {
                if (fds[i].fd >= 0) {
                    ::close(fds[i].fd);
                    fds[i].fd = -1;
                }
            }

            int status = 0;
            if (cancelled) {
                ::kill(pid, SIGTERM);
                bool reaped = false;
                for (int attempt = 0; attempt < 50; ++attempt) {
                    pid_t const result = ::waitpid(pid, &status, WNOHANG);
                    if (result == pid || result < 0) {
                        reaped = true;
                        break;
                    }
                    std::this_thread::sleep_for(std::chrono::milliseconds(10));
                }
                if (!reaped) {
                    ::kill(pid, SIGKILL);
                    while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
                }
            } else {
                while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
            }
            if (!answer_path.empty()) {
                ::unlink(answer_path.c_str());
            }
            if (!facts_out_path.empty()) {
                facts_out = facts::decode(read_file(facts_out_path));
                ::unlink(facts_out_path.c_str());
            }
            if (!facts_in_path.empty()) {
                ::unlink(facts_in_path.c_str());
            }
            if (WIFEXITED(status)) {
                return WEXITSTATUS(status);
            }
            return -1;
        }

        [[nodiscard]] std::vector<std::string> catalog_args(std::string_view mode) {
            return {"--for", std::string(mode)};
        }

        [[nodiscard]] std::string build_catalog(session_state& session, std::string_view mode) {
            std::vector<std::string> const args = catalog_args(mode);
            dynamic_scope                  scope{*session.current};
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
                auto setup =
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
                if (method != "session/cancel") {
                    return;
                }
                auto const params = message.value("params", json::object());
                auto const found  = m_sessions.find(params.value("sessionId", std::string{}));
                if (found != m_sessions.end()) {
                    found->second->cancelled = true;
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
                        {  "protocolVersion",version                                             },
                        {"agentCapabilities",
                         {
                         {"loadSession", true},
                         {"promptCapabilities",
                         {
                         {"image", false},
                         {"audio", false},
                         {"embeddedContext", true},
                         }},
                         {"mcpCapabilities",
                         {
                         {"http", false},
                         {"sse", false},
                         }},
                         {"sessionCapabilities",
                         {
                         {"resume", json::object()},
                         {"close", json::object()},
                         }},
                         }                           },
                        {        "agentInfo",
                         {
                         {"name", "dana"},
                         {"title", "Dana"},
                         {"version", "1"},
                         }                           },
                        {           "agents",  agents},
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
                    session_state& session = *found->second;
                    session.record.title   = title;
                    persist(session);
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
                    session.record.history        = json::array();
                    session.record.messages       = json::array();
                    session.record.timeline       = json::array();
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
                return error_for(request, kMethodNotFound, "method not found: " + std::string(method));
            }

            json new_session(json const& request, json const& params, environment const& base) {
                std::string const cwd = params.value("cwd", std::string{});
                if (cwd.empty() || !std::filesystem::path(cwd).is_absolute()) {
                    return error_for(request, kInvalidParams, "session/new: cwd must be an absolute path");
                }
                auto session               = std::make_unique<session_state>(base, cwd, m_options);
                session->record.id         = "sess_" + ai::uuid4();
                session->record.agent      = params.value("agent", m_options.agent);
                session->permission_policy = build_session_policy(session->env);
                session->record.created =
                  std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count();
                session->record.updated = session->record.created;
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
                    session.record.title = text::title_from_input(text);
                }

                if (m_options.echo) {
                    m_connection.write(session_update(id, user_message_update(text, "user_" + ai::uuid4())));
                    m_connection.write(session_update(id, agent_message_update(text, "agent_" + ai::uuid4())));
                    session.record.history.push_back(json{
                      {"role", "user"},
                      {"text",   text}
                    });
                    session.record.history.push_back(json{
                      {"role", "assistant"},
                      {"text",        text}
                    });
                    persist(session);
                    return make_response(request.at("id"),
                                         json{
                                           {"stopReason", "end_turn"}
                    });
                }

                std::string reason;
                try {
                    reason = m_options.chain ? run_chain(session, text) : run_prompt(session, text);
                } catch (std::exception const& failure) {
                    return error_for(request, kInternalError, failure.what());
                }
                return make_response(request.at("id"),
                                     json{
                                       {"stopReason", reason}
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
                  {"sessionId",session.record.id                               },
                  { "toolCall",
                   {
                   {"toolCallId", call.id},
                   {"title", title.empty() ? tool_title(call) : title},
                   {"name", call.name},
                   {"kind", kind_for(call.name)},
                   {"rawInput", call.input},
                   }                             },
                  {  "options",           options},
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

            // A chain child asks through the socketpair; translate its request
            // into the same editor round-trips the in-process turn uses.
            nlohmann::json handle_ask(session_state& session, nlohmann::json const& request) {
                std::string const kind = request.value("kind", "");
                if (kind == "permission") {
                    tool_call::call call;
                    call.id                 = "ask";
                    call.name               = request.value("action", std::string("tool"));
                    call.input              = json::object();
                    call.input["resources"] = request.value("resources", json::array());
                    json response{
                      {"kind", "permission"}
                    };
                    switch (request_permission(session, call, request.value("message", std::string{}))) {
                        case permission_result::allow_once: response["reply"] = "once"; break;
                        case permission_result::allow_always: response["reply"] = "always"; break;
                        case permission_result::reject:
                            response["reply"]    = "reject";
                            response["feedback"] = "rejected by the user";
                            break;
                        case permission_result::cancelled:
                            response["reply"]    = "reject";
                            response["feedback"] = "cancelled";
                            break;
                    }
                    return response;
                }
                if (kind == "question") {
                    std::vector<question::item> items;
                    for (auto const& raw : request.value("items", json::array())) {
                        if (!raw.is_object()) {
                            continue;
                        }
                        question::item item;
                        item.question = raw.value("question", std::string{});
                        item.header   = raw.value("header", std::string{});
                        item.multiple = raw.value("multiple", false);
                        for (auto const& option : raw.value("options", json::array())) {
                            item.options.push_back(
                              {option.value("label", std::string{}), option.value("description", std::string{})});
                        }
                        items.push_back(std::move(item));
                    }
                    auto const answer = request_question(session, items);
                    json       response{
                      {"kind", "question"}
                    };
                    if (!answer) {
                        response["cancelled"] = true;
                        return response;
                    }
                    response["cancelled"] = false;
                    response["answers"]   = json::array();
                    for (std::size_t index = 0; index < answer->selected.size(); ++index) {
                        response["answers"].push_back({
                          {"selected", answer->selected[index]},
                          {  "custom",   answer->custom[index]},
                        });
                    }
                    return response;
                }
                return json{
                  {     "kind", kind},
                  {"cancelled", true}
                };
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

                permission::ask_fn ask = [this, &session, &call](permission::request const&) -> permission::reply {
                    switch (request_permission(session, call)) {
                        case permission_result::allow_once: return {permission::reply_kind::once, {}};
                        case permission_result::allow_always: return {permission::reply_kind::always, {}};
                        case permission_result::reject: return {permission::reply_kind::reject, "rejected by the user"};
                        case permission_result::cancelled: return {permission::reply_kind::reject, "cancelled"};
                    }
                    return {permission::reply_kind::reject, "rejected by the user"};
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
                        result.content       = result.error_message + ": " + tool_title(call) + "\n";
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

                std::string const title = tool_title(call);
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
                    dynamic_scope scope{*session.current};
                    executed = execute_tool(call, session.ctx, run_options);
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
                    executed.folded)));
                timeline_tool_finish(session, call.id, status, executed.content, executed.folded);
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
                // in the chain: the `reply` prompt resolves it from the
                // `DANA_REPLY_ACTOR` we export to the child and turns it into the
                // reply variant (`.ai.reply`/`.chat.reply`). Scan in order so a
                // `.reply` after a new `.ai.*` in the same chain uses that one.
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
                bool const        plain_output = first_name == "cli";
                std::string const command_line = display_chain_line(user_text);
                timeline_push(session,
                              json{
                                {"kind",       "user"},
                                {"text", command_line},
                });
                persist(session);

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
                    if (sent < start) {
                        sent = start;
                    }
                    if (output.size() <= sent) {
                        return;
                    }
                    std::string_view const piece(output.data() + sent, output.size() - sent);
                    sent           = output.size();
                    output_started = true;
                    if (step_folded) {
                        folded_sent = true;
                    }
                    m_connection.write(
                      session_update(session.record.id,
                                     chain_output_update(piece, plain_output, output_id, step_folded)));
                };

                auto const on_stdout = [&](std::string_view chunk) {
                    output.append(chunk);
                    if (acted) {
                        m_connection.write(session_update(session.record.id, agent_message_update(chunk, message_id)));
                    } else {
                        flush_chain_output(false);
                    }
                };

                auto const on_ask = [this, &session](nlohmann::json const& request) {
                    return handle_ask(session, request);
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
                   thought_id](nlohmann::json const& event) {
                      std::string const event_kind = event.value("event", std::string{});
                      std::string const child_id   = event.value("id", std::string{});
                      std::string const name       = event.value("name", std::string{});
                      if (event_kind == "thinking") {
                          std::string const text = event.value("text", std::string{});
                          if (!text.empty()) {
                              m_connection.write(
                                session_update(session.record.id, agent_thought_update(text, thought_id)));
                              timeline_append_text(session, "thought", thought_id, text);
                          }
                      } else if (event_kind == "model") {
                          std::string const model = event.value("model", std::string{});
                          if (!model.empty()) {
                              step_model           = model;
                              session.record.model = model;
                              emit_usage(session);
                              persist(session);
                          }
                      } else if (event_kind == "agent") {
                          std::string const selected = event.value("agent", std::string{});
                          if (!selected.empty()) {
                              session.record.agent      = selected;
                              session.permission_policy = build_session_policy(session.env);
                              persist(session);
                              m_connection.write(session_update(session.record.id, agent_changed_update(selected)));
                          }
                      } else if (event_kind == "usage") {
                          auto const usage = ai::parse_token_usage(event.value("data", nlohmann::json::object()));
                          if (!usage.empty()) {
                              step_usage.add(usage);
                              record_usage(session, usage);
                          }
                      } else if (event_kind == "tool_start") {
                          std::string const tool_id = "chain_" + ai::uuid4();
                          tool_ids[child_id]        = tool_id;
                          tool_starts[child_id]     = std::chrono::steady_clock::now();
                          std::string const title   = event.value("title", name);
                          m_connection.write(session_update(
                            session.record.id,
                            tool_call_update(tool_id,
                                             title,
                                             name,
                                             kind_for(name),
                                             "in_progress",
                                             event.value("input", nlohmann::json::object()))));
                          timeline_tool_start(session, tool_id, title, name, "in_progress");
                          persist(session);
                      } else if (event_kind == "tool_end") {
                          auto const        found   = tool_ids.find(child_id);
                          std::string const tool_id = found != tool_ids.end() ? found->second : "chain_" + ai::uuid4();
                          std::string const status  = event.value("status", std::string{"completed"});
                          std::string const content = event.value("content", std::string{});
                          bool const        folded  = event.value("folded", false);
                          std::int64_t      duration_ms = 0;
                          if (auto const start = tool_starts.find(child_id); start != tool_starts.end()) {
                              duration_ms = elapsed_ms(start->second);
                              tool_starts.erase(start);
                          }
                          m_connection.write(session_update(
                            session.record.id,
                            tool_call_status_update(
                              tool_id,
                              status,
                              tool_content(content),
                              session.record.agent,
                              duration_ms,
                              json(),
                              folded)));
                          timeline_tool_finish(session, tool_id, status, content, folded);
                          timeline_set_meta(session, "tool", tool_id, session.record.agent, duration_ms, json());
                          persist(session);
                      } else if (event_kind == "folded") {
                          step_folded = step_folded || event.value("folded", false);
                          if (step_folded && stream_chain_output && output_started && !folded_sent) {
                              folded_sent = true;
                              m_connection.write(
                                session_update(session.record.id,
                                               chain_output_update({}, plain_output, output_id, true)));
                          }
                      }
                  };

                auto const step_start = std::chrono::steady_clock::now();
                facts      next_facts;
                int const  status = run_chain_process(
                  tokens,
                  previous,
                  reply_actor,
                  reply_answer,
                  session.record.agent,
                  session.chain_facts,
                  next_facts,
                  session.record.id,
                  on_ask,
                  on_progress,
                  on_stdout,
                  [this, &session] {
                      return poll_cancel(session);
                  },
                  errors);
                if (session.cancelled) {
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
                            m_connection.write(session_update(session.record.id,
                                                              chain_output_update({}, plain_output, output_id, true)));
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

                session.record.history.push_back(json{
                  {"role",       "user"},
                  {"text", command_line}
                });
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
                  {"context",      output}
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
                timeline_push(session,
                              json{
                                {"kind",    "user"},
                                {"text", user_text},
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
                            m_connection.write(
                              session_update(session.record.id, agent_thought_update(event.text, thought_id)));
                            timeline_append_text(session, "thought", thought_id, event.text);
                        }
                    };
                    auto const turn_start = std::chrono::steady_clock::now();
                    auto       out        = [](std::string_view) {};
                    auto       err        = [](std::string_view) {};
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
                        call.id                  = native.id;
                        call.name                = native.name;
                        call.input               = native.arguments;
                        call.source              = tool_call::call_source::native;
                        tool_result const result = execute_call(session, call);
                        if (session.cancelled) {
                            return std::nullopt;
                        }
                        results.push_back({native.id, result.content});
                        text::append_block(
                          blocks,
                          tool_call::format_result(call, result.content, to_exit_code(result.status), ok(result)));
                    }
                    session.chat->append_tool_results(results);
                    return blocks;
                };
                io.run_tools = [&](std::string_view answer) -> std::optional<std::string> {
                    auto calls = tool_call::extract(answer);
                    if (plain || calls.empty()) {
                        return std::nullopt;
                    }
                    std::string blocks;
                    for (auto& call : calls) {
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
