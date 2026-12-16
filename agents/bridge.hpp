#pragma once

// The two transports an agent can talk through. A bridge owns the opened
// provider conversation and hides whether that is a browser chat (text protocol,
// site-owned history) or an HTTP API (native tool calls, structured transcript).
//
// The agent asks the bridge for capabilities; it never branches on a `bool
// native` itself.

#include "../ai/cli.hpp"
#include "../ai/sink_session.hpp"

#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace dana::agents {

    /**
     * The agent type
     */
    enum struct [[nodiscard]] bridge_mode : std::uint8_t {
        chat, // using the chat interface
        api,  // using the normal, usually costlier, API interface of the AI
    };

    // todo: remove this:
    struct [[nodiscard]] bridge_capabilities {
        bridge_mode mode           = bridge_mode::chat;
        bool        native_tools   = false;
        bool        owns_history   = false;
        std::size_t context_tokens = 0;
    };

    // The per-bridge wiring: the provider CLI options, the loop's output
    // callbacks, and the optional compaction summarizer.
    struct [[nodiscard]] bridge_config {
        ai::cli_options                       cli{};
        std::function<void(std::string_view)> out;
        std::function<void(std::string_view)> err;
        // Optional LLM summarizer for compaction. Empty for chat sessions.
        // todo: I don't think we should have the summarizer be inside the bridge; summarization technique that we need for chat is to create a new chat, obviously that technique cannot be done inside the bridge with this summarizer function. Remove this, and re-design summarization so the agent itself that has access to all the things it needs for making it work, can do that.
        std::function<std::string(std::string_view)> summarize;
    };

    // The transport interface the agent loop drives. Implementations own the
    // provider conversation and expose only the capabilities the loop needs.
    struct [[nodiscard]] bridge {
        bridge()          = default;
        virtual ~bridge() = default;

        bridge(bridge const&)            = delete;
        bridge& operator=(bridge const&) = delete;
        bridge(bridge&&)                 = delete;
        bridge& operator=(bridge&&)      = delete;

        // todo: remove this; what an absolutely stupid idea; we don't need `bridge_capabilities` at all when we individually can query them from bridge itself.
        [[nodiscard]] virtual bridge_capabilities capabilities() const noexcept = 0;

        [[nodiscard]] virtual bridge_mode mode() const noexcept = 0;

        // todo: there's no need for this to be a virtual function; this information can be directly get from the provider; so make returning the provider the virtual call.
        [[nodiscard]] virtual bool native_tools() const noexcept = 0;
        // todo: there's no need for this to be a virtual function either:
        [[nodiscard]] virtual bool owns_history() const noexcept = 0;

        [[nodiscard]] virtual ai::turn_result send(std::string_view prompt) = 0;

        virtual void               append_tool_results(std::vector<ai::tool_result_message> const& results) = 0;
        [[nodiscard]] virtual bool is_answered(std::string_view call_id) const                              = 0;
        virtual void               save()                                                                   = 0;

        // todo: why do we need a virtual function for conversation when it's inside the session?
        [[nodiscard]] virtual ai::conversation& conversation() = 0;
        [[nodiscard]] virtual ai::sink_session& session()      = 0;

        // todo: do we need these to be virtual functions?
        [[nodiscard]] virtual std::string const&                           provider() const noexcept       = 0;
        [[nodiscard]] virtual std::string const&                           model() const noexcept          = 0;
        [[nodiscard]] virtual std::size_t                                  context_tokens() const noexcept = 0;
        [[nodiscard]] virtual std::function<std::string(std::string_view)> summarizer() const              = 0;
    };

    /// Choose `api_bridge` when the provider advertises an HTTP API, `chat_bridge` otherwise.
    [[nodiscard]] std::unique_ptr<bridge> make_bridge(ai::sink_session session, bridge_config config);

} // namespace dana::agents
