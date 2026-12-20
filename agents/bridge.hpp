#pragma once

// The two transports an agent can talk through. A bridge owns the opened
// provider conversation and hides whether that is a browser chat (text protocol,
// site-owned history) or an HTTP API (native tool calls, structured transcript).
//
// The bridge is only an execution seam: session metadata lives on
// `opened_transport` (derived from the provider/session), and compaction policy
// belongs to the agent's context policy, not the transport.

#include "../ai/cli.hpp"
#include "../ai/sink_session.hpp"

#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>
#include <cstdint>

namespace dana::agents {

    /**
     * The agent type
     */
    enum struct [[nodiscard]] bridge_mode : std::uint8_t {
        chat, // using the chat interface
        api,  // using the normal, usually costlier, API interface of the AI
    };

    // The per-bridge wiring: only the loop's output callbacks. Provider CLI
    // options live on the session and are never copied here.
    struct [[nodiscard]] bridge_io {
        std::function<void(std::string_view)>        out;
        std::function<void(std::string_view)>        err;
        std::function<void(ai::stream_event const&)> on_event;
    };

    // The transport operations seam the agent loop drives. Implementations
    // borrow the session owned by `opened_transport`.
    struct [[nodiscard]] bridge {
        bridge()          = default;
        virtual ~bridge() = default;

        bridge(bridge const&)            = delete;
        bridge& operator=(bridge const&) = delete;
        bridge(bridge&&)                 = delete;
        bridge& operator=(bridge&&)      = delete;

        // Send one prompt. `summarize` is supplied by the agent's context
        // policy for native/API compaction; chat transports receive an empty
        // callback and use the agent's fresh-chat handoff instead.
        [[nodiscard]] virtual ai::turn_result send(std::string_view                             prompt,
                                                   std::function<std::string(std::string_view)> summarize) = 0;

        virtual void               append_tool_results(std::vector<ai::tool_result_message> const& results) = 0;
        [[nodiscard]] virtual bool is_answered(std::string_view call_id) const                              = 0;
        virtual void               save()                                                                   = 0;
    };

    // The opened provider session plus the transport operations bound to it.
    // `session` is held through a unique_ptr so moving this value never
    // invalidates the reference borrowed by `ops`.
    struct [[nodiscard]] opened_transport {
        opened_transport(std::unique_ptr<ai::sink_session> session, std::unique_ptr<bridge> operations);

        opened_transport(opened_transport const&)            = delete;
        opened_transport& operator=(opened_transport const&) = delete;
        opened_transport(opened_transport&&)                 = default;
        opened_transport& operator=(opened_transport&&)      = default;
        ~opened_transport()                                  = default;

        [[nodiscard]] ai::sink_session&        session() const noexcept;
        [[nodiscard]] bridge&                  operations() const noexcept;
        [[nodiscard]] bridge_mode              mode() const noexcept;
        [[nodiscard]] bool                     native_tools() const noexcept;
        [[nodiscard]] bool                     owns_history() const noexcept;
        [[nodiscard]] ai::provider_info const& provider_info() const;
        [[nodiscard]] ai::conversation&        conversation() const;
        [[nodiscard]] std::size_t              context_tokens() const noexcept;
        [[nodiscard]] std::string const&       model() const noexcept;

      private:
        std::unique_ptr<ai::sink_session> m_session;
        std::unique_ptr<bridge>           m_ops;
    };

    /// Build the concrete bridge for an already-opened session.
    [[nodiscard]] std::unique_ptr<bridge> make_bridge(ai::sink_session& session, bridge_io wiring);

    /// Open a transport value owning `session` and its bridge operations.
    [[nodiscard]] std::unique_ptr<opened_transport> make_transport(ai::sink_session session, bridge_io wiring);

} // namespace dana::agents
