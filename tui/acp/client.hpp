#pragma once

// The TUI's ACP client: spawn `prompt --acp-agent` as a child and speak
// newline-delimited JSON-RPC 2.0 over its stdio. It owns no engine headers, so
// the UI is fully isolated behind the protocol.

#include "acp/protocol.hpp"

#include <cstdint>
#include <functional>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace dana::tui::acp {

    // Token counts attached to one response (assistant message or tool call).
    struct [[nodiscard]] token_usage {
        std::int64_t prompt_tokens     = 0;
        std::int64_t completion_tokens = 0;
        std::int64_t total_tokens      = 0;

        // todo: this can be a free function
        [[nodiscard]] bool empty() const {
            return prompt_tokens == 0 && completion_tokens == 0 && total_tokens == 0;
        }
    };

    struct [[nodiscard]] update {
        std::string  kind; // todo: can this be an enum?
        std::string  text;
        std::string  message_id;
        std::string  tool_call_id;
        std::string  title;
        std::string  name;
        std::string  status;
        std::string  agent;
        std::string  model;
        std::int64_t duration_ms = -1;
        int          exit_code   = -1;
        token_usage  usage;
        // Cumulative session usage carried by `session_usage` updates.
        std::int64_t   input_tokens   = 0;
        std::int64_t   output_tokens  = 0;
        std::int64_t   total_tokens   = 0;
        std::int64_t   context_tokens = 0;
        std::int64_t   context_limit  = 0;
        bool           plain          = false;
        bool           folded         = false;
        std::string    component_kind;
        std::string    component_id;
        nlohmann::json component_data    = nlohmann::json::object();
        nlohmann::json component_actions = nlohmann::json::object();
        bool           component_append  = false;
        nlohmann::json raw               = nlohmann::json::object();
    };

    /// One selectable agent, as advertised by the ACP `initialize` response.
    /// Presentation is the client's concern: the TUI derives the badge color from the name,
    /// so the wire format stays purely descriptive.
    struct [[nodiscard]] agent_entry {
        std::string name;
        std::string title;
        std::string description;
    };

    struct [[nodiscard]] permission_option {
        std::string id;
        std::string name;
        std::string kind;
    };

    struct [[nodiscard]] permission_request {
        std::int64_t                   id = 0;
        std::string                    session_id;
        std::string                    tool_call_id;
        std::string                    title;
        std::string                    name;
        std::string                    kind;
        nlohmann::json                 raw_input = nlohmann::json::object();
        std::vector<permission_option> options;
    };

    struct [[nodiscard]] question_option {
        std::string label;
        std::string description;
    };

    struct [[nodiscard]] question_item {
        std::string                  question;
        std::string                  header;
        bool                         multiple = false;
        std::vector<question_option> options;
    };

    struct [[nodiscard]] question_request {
        std::int64_t               id = 0;
        std::string                session_id;
        std::vector<question_item> items;
    };

    struct [[nodiscard]] client {
        client() = default;
        ~client();

        client(client const&)            = delete;
        client& operator=(client const&) = delete;

        bool spawn(std::vector<std::string> const& argv, std::string const& cwd, std::string& error);

        bool                       initialize(std::string& error);
        std::optional<std::string> new_session(
          std::string const& cwd,
          std::string&       error,
          std::string const& agent             = {},
          std::string*       model             = nullptr,
          bool               continue_terminal = false);
        bool
        load_session(std::string const& id, std::string const& cwd, std::string& error, std::string const& agent = {});
        // Restore a session's state without replaying its history (the TUI already
        // rendered it from the store).
        bool resume_session(std::string const& id,
                            std::string const& cwd,
                            std::string&       error,
                            std::string const& agent = {});
        bool close_session(std::string const& id, std::string& error);
        bool reset_session(std::string const& id, std::string& error);
        // Cut a live session back to the start of turn `boundary` (0-based).
        bool revert_session(std::string const& id, std::int64_t boundary, std::string& error);
        // Copy the prefix [0, boundary) into a new stored session and return
        // its id. The source session is left untouched.
        std::optional<std::string>
        fork_session(std::string const& id, std::int64_t boundary, std::string& error, std::string const& title = {});
        bool rename_session(std::string const& id, std::string const& title, std::string& error);
        // Change the agent for a live session. The engine reopens the
        // conversation so the new agent's tool set applies.
        bool set_agent(std::string const& id, std::string const& agent, std::string& error);

        [[nodiscard]] std::vector<agent_entry> const& agents() const {
            return agents_;
        }

        bool send_prompt(std::string const& session, std::string const& text, std::string& error);
        bool cancel(std::string const& session, std::string& error);
        void respond_permission(std::int64_t request_id, std::string const& option_id);
        // Answer a `session/request_question` request. `answers` is one object
        // per question with `selected` labels and optional `custom` text; an
        // empty optional cancels the question.
        void respond_question(std::int64_t request_id, nlohmann::json const& answers);
        void cancel_question(std::int64_t request_id);
        // Invoke a component action by echoing the opaque token the agent sent
        // in a `component` update.
        void send_action(std::string const& session, std::string const& token, nlohmann::json const& payload = {});

        // Drain whatever the child has written. `timeout_ms` only bounds the
        // wait for the first byte.
        void poll(int timeout_ms);

        [[nodiscard]] int fd() const {
            return out_fd_;
        }

        [[nodiscard]] bool alive() const {
            return pid_ > 0 && !eof_;
        }

        void set_on_update(std::function<void(update const&)> callback);
        void set_on_permission(std::function<void(permission_request const&)> callback);
        void set_on_question(std::function<void(question_request const&)> callback);
        void set_on_prompt_done(std::function<void(bool, std::string const&, std::string const&)> callback);
        void set_on_log(std::function<void(std::string_view)> callback);

        void stop();

      private:
        bool read_once(int timeout_ms, std::string& error);
        void handle(nlohmann::json const& message);
        bool write(nlohmann::json const& message);

        std::optional<nlohmann::json> request_sync(
          std::string_view      method,
          nlohmann::json const& params,
          std::string&          error,
          int                   timeout_ms = 30'000);

        int          in_fd_  = -1;
        int          out_fd_ = -1;
        int          err_fd_ = -1;
        std::int64_t pid_    = -1;
        bool         eof_    = false;

        dana::acp::message_decoder decoder_;
        std::int64_t               next_id_ = 1;

        std::unordered_map<std::int64_t, std::function<void(nlohmann::json const&)>> pending_;

        // Agents advertised by the last `initialize`.
        std::vector<agent_entry> agents_;

        std::function<void(update const&)>                                on_update_;
        std::function<void(permission_request const&)>                    on_permission_;
        std::function<void(question_request const&)>                      on_question_;
        std::function<void(bool, std::string const&, std::string const&)> on_prompt_done_;
        std::function<void(std::string_view)>                             on_log_;
    };

    // Locate the `prompt` binary next to the current executable, then on PATH.
    [[nodiscard]] std::string find_prompt_binary();

} // namespace dana::tui::acp
