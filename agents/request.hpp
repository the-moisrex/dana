#pragma once

// What an agent receives from the dispatcher: the chain view, the parsed
// config, the display callbacks, a session-operations boundary and a factory
// that opens the provider transport. The agent owns everything after this
// point; the dispatcher never builds prompts, toolsets or permissions.

#include "../runtime/alias.hpp"
#include "../runtime/stage.hpp"
#include "agent.hpp"
#include "permission.hpp"

#include <functional>
#include <memory>
#include <nlohmann/json.hpp>
#include <string>
#include <string_view>
#include <vector>

namespace dana {
    struct tool_result;
}

namespace dana::ai {
    struct provider_info;
}

namespace dana::agents {

    struct opened_transport;

    /**
     * The pieces the agent prepares before opening a transport: native tool
     * definitions, the system prompt (native only) and the catalog fingerprint
     * the session records.
     */
    struct [[nodiscard]] transport_spec {
        std::vector<nlohmann::json> tools;
        std::string                 system_prompt;
        std::string                 catalog_fingerprint;
    };

    /**
     * The operations view over a session. Agents never open dana.db directly;
     * they call these helpers. The concrete implementation lives in
     * `agents/session.cpp`.
     */
    struct [[nodiscard]] session_ops {
        session_ops()          = default;
        virtual ~session_ops() = default;

        session_ops(session_ops const&)            = delete;
        session_ops& operator=(session_ops const&) = delete;
        session_ops(session_ops&&)                 = delete;
        session_ops& operator=(session_ops&&)      = delete;

        virtual void publish(std::string_view key, std::string_view value) = 0;
        virtual void unpublish(std::string_view key)                       = 0;

        [[nodiscard]] virtual std::string const& context() const                     = 0;
        virtual void                             append(tool_result const& result)   = 0;
        virtual void                             replace(tool_result const& result)  = 0;
        virtual void                             append_text(std::string_view text)  = 0;
        virtual void                             replace_text(std::string_view text) = 0;

        virtual void                       rollback(std::size_t turns)                            = 0;
        [[nodiscard]] virtual std::string  fork(std::string_view boundary)                        = 0;
        [[nodiscard]] virtual agent_result run_subagent(std::string_view name, std::string input) = 0;
    };

    /// Everything the dispatcher hands an agent for one run: the chain view,
    /// input, parsed config, aliases, display hooks, session boundary and
    /// transport factory. All borrowed pointers outlive the run.
    struct [[nodiscard]] agent_request {
        view const*         chain = nullptr;
        std::string_view    input;
        agent_config        config;
        alias::table const* aliases = nullptr;
        agent_display       display;
        session_ops*        session       = nullptr;
        // The resolved provider's static description (native tool support, etc.).
        ai::provider_info const* provider = nullptr;
        // The transport's approval flow (TTY prompt, ACP request, unattended
        // reject) and its interactive question channel.
        transport_policy transport;
        // Open the provider transport. An empty `model_override` is the initial
        // session; a non-empty one reopens the provider with that model (the
        // chat fallback). `fresh_chat` opens a new provider conversation instead
        // of resuming the saved one. The agent owns the returned transport. The
        // callable is borrowed: the request lives for the duration of
        // `agent::run`.
        std::function_ref<
          std::unique_ptr<opened_transport>(std::string_view model_override, transport_spec const&, bool fresh_chat)>
          open_transport;
        // Set by the agent when `config.print_prompt` is true: the rendered
        // first prompt, without opening a provider session.
        std::string* rendered_prompt = nullptr;
    };

} // namespace dana::agents
