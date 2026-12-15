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

    enum struct [[nodiscard]] bridge_mode : unsigned char {
        chat,
        api,
    };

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

        [[nodiscard]] virtual bridge_capabilities capabilities() const noexcept = 0;

        [[nodiscard]] virtual bridge_mode mode() const noexcept         = 0;
        [[nodiscard]] virtual bool        native_tools() const noexcept = 0;
        [[nodiscard]] virtual bool        owns_history() const noexcept = 0;

        [[nodiscard]] virtual ai::turn_result send(std::string_view prompt) = 0;

        virtual void               append_tool_results(std::vector<ai::tool_result_message> const& results) = 0;
        [[nodiscard]] virtual bool is_answered(std::string_view call_id) const                              = 0;
        virtual void               save()                                                                   = 0;

        [[nodiscard]] virtual ai::conversation& conversation() = 0;
        [[nodiscard]] virtual ai::sink_session& session()      = 0;

        [[nodiscard]] virtual std::string const&                           provider() const noexcept       = 0;
        [[nodiscard]] virtual std::string const&                           model() const noexcept          = 0;
        [[nodiscard]] virtual std::size_t                                  context_tokens() const noexcept = 0;
        [[nodiscard]] virtual std::function<std::string(std::string_view)> summarizer() const              = 0;
    };

    // Choose `api_bridge` when the provider advertises an HTTP API, `chat_bridge`
    // otherwise.
    [[nodiscard]] std::unique_ptr<bridge> make_bridge(ai::sink_session session, bridge_config config);

} // namespace dana::agents
