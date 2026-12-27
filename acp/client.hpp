#pragma once

// The ACP client (Phase 8B): connect to an external coding agent, negotiate its
// capabilities, manage sessions and stream a prompt turn's updates.
//
// The client is the mirror of `acp::agent`: it speaks the same newline-delimited
// JSON-RPC 2.0 protocol, but from the editor side. A remote agent's
// `session/request_permission` request is answered through the local policy
// engine, so a remote agent cannot widen what this machine allows.

#include "../runtime/policy.hpp"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace dana::tool_call {
    struct call;
} // namespace dana::tool_call

namespace dana::lsp {
    class transport;
} // namespace dana::lsp

namespace dana::acp {

    struct [[nodiscard]] agent_config {
        std::string              name;
        std::vector<std::string> command;
        std::vector<std::string> env; // "KEY=VALUE" entries
        std::filesystem::path    cwd;
    };

    struct [[nodiscard]] agent_capabilities {
        bool        load_session     = false;
        bool        resume           = false;
        bool        close            = false;
        bool        image            = false;
        bool        audio            = false;
        bool        embedded_context = false;
        std::string name;
        std::string version;
    };

    struct [[nodiscard]] session_update_info {
        std::string    kind; // sessionUpdate
        std::string    text; // the text of a message/thought chunk, when present
        std::string    message_id;
        std::string    tool_call_id;
        std::string    title;
        std::string    status;
        nlohmann::json raw = nlohmann::json::object();
    };

    // One live connection to an external ACP agent.
    class [[nodiscard]] client {
      public:
        static std::unique_ptr<client> connect(agent_config const& config, std::string& error);

        ~client();
        client(client const&)            = delete;
        client& operator=(client const&) = delete;
        client(client&&)                 = delete;
        client& operator=(client&&)      = delete;

        [[nodiscard]] bool                      initialize(std::string& error);
        [[nodiscard]] agent_capabilities const& capabilities() const;

        [[nodiscard]] std::optional<std::string> new_session(std::filesystem::path const& cwd, std::string& error);
        [[nodiscard]] bool load_session(std::string_view id, std::filesystem::path const& cwd, std::string& error);
        [[nodiscard]] bool resume_session(std::string_view id, std::filesystem::path const& cwd, std::string& error);

        // Run one prompt turn. Every `session/update` notification is passed to
        // `on_update`; a `session/request_permission` request is answered from
        // the policy engine (or rejected when none is set). Returns the stop
        // reason (`end_turn`, `cancelled`, …) or nullopt with `error`.
        [[nodiscard]] std::optional<std::string> prompt(
          std::string_view                                       session_id,
          std::string_view                                       text,
          std::function<void(session_update_info const&)> const& on_update,
          std::string&                                           error);

        [[nodiscard]] bool cancel(std::string_view session_id, std::string& error);

        // The engine consulted for permission requests. Not owned.
        void set_policy(policy::engine* engine, std::filesystem::path cwd);

        [[nodiscard]] std::string const& agent_name() const {
            return m_name;
        }

      private:
        client() = default;

        [[nodiscard]] std::optional<nlohmann::json>
        request(std::string_view method, nlohmann::json const& params, std::string& error);

        [[nodiscard]] bool send(nlohmann::json const& message, std::string& error);

        // Answer a `session/request_permission` request from the local policy.
        void answer_permission(nlohmann::json const& request);

        std::string                     m_name;
        std::unique_ptr<lsp::transport> m_transport;
        std::int64_t                    m_next_id = 1;
        agent_capabilities              m_capabilities;
        policy::engine*                 m_policy = nullptr;
        std::filesystem::path           m_cwd;
    };

    // Where the agent list lives: `<git-root>/.prompt/acp.json` then
    // `$XDG_CONFIG_HOME/prompt/acp.json` (project entries win a name clash).
    [[nodiscard]] std::filesystem::path agents_path(std::filesystem::path const& git_root);

    [[nodiscard]] std::vector<agent_config> load_agents(std::filesystem::path const& git_root, std::string& error);

} // namespace dana::acp
