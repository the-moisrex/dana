#pragma once

// ACP base protocol (Phase 8B): newline-delimited JSON-RPC 2.0 over stdio.
//
// ACP reuses JSON-RPC 2.0 framing like MCP, but has its own integer protocol
// version, error codes and session/update vocabulary. The decoder is
// incremental and bounded, so a peer that never terminates a line (or sends an
// oversized one) is reported instead of growing the buffer without limit.

#include <cstddef>
#include <cstdint>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <string_view>

namespace dana::acp {

    using nlohmann::json;

    // ACP protocol versions are a single MAJOR integer.
    inline constexpr int kProtocolVersion = 1;

    // The largest single message we accept.
    inline constexpr std::size_t kMaxMessageSize = std::size_t{64} * 1024U * 1024U;

    // JSON-RPC 2.0 error codes plus ACP's reserved additions.
    inline constexpr int kParseError       = -32'700;
    inline constexpr int kInvalidRequest   = -32'600;
    inline constexpr int kMethodNotFound   = -32'601;
    inline constexpr int kInvalidParams    = -32'602;
    inline constexpr int kInternalError    = -32'603;
    inline constexpr int kRequestCancelled = -32'800;
    inline constexpr int kAuthRequired     = -32'000;
    inline constexpr int kResourceNotFound = -32'002;

    [[nodiscard]] std::string encode(json const& message);

    struct [[nodiscard]] message_decoder {
        void feed(std::string_view data);

        // The next complete message, or nullopt when more bytes are needed.
        [[nodiscard]] std::optional<json> next();

        [[nodiscard]] bool               failed() const;
        [[nodiscard]] std::string const& error() const;

      private:
        std::string m_buffer;
        std::string m_error;
    };

    [[nodiscard]] json make_request(std::int64_t request_id, std::string_view method, json params = json::object());
    [[nodiscard]] json make_notification(std::string_view method, json params = json::object());
    [[nodiscard]] json make_response(std::int64_t request_id, json result);
    [[nodiscard]] json make_error_response(std::int64_t request_id, int code, std::string_view message);

    // ---- content blocks ----------------------------------------------------
    [[nodiscard]] json text_block(std::string_view text);
    [[nodiscard]] json resource_link_block(std::string_view uri, std::string_view name);

    // Concatenate the text of every text/resource block in a `session/prompt`
    // array. Unknown block types are ignored (the caller advertised no support).
    [[nodiscard]] std::string prompt_text(json const& prompt);

    // ---- session/update notifications --------------------------------------
    [[nodiscard]] json session_update(std::string_view session_id, json update);
    [[nodiscard]] json user_message_update(std::string_view text, std::string_view message_id = {});
    [[nodiscard]] json agent_message_update(std::string_view text, std::string_view message_id = {});
    [[nodiscard]] json agent_thought_update(std::string_view text, std::string_view message_id = {});
    // Chain mode: the accumulated prompt script and the newly added context.
    [[nodiscard]] json chain_script_update(std::string_view text);
    [[nodiscard]] json chain_context_update(std::string_view text);
    // Chain mode: output from a non-actor prompt (`.cli`, `.list`, ...) that the
    // client should show to the user rather than treat as silent context. `plain`
    // marks raw command output (`.cli`) that should keep its line breaks verbatim.
    [[nodiscard]] json chain_output_update(
      std::string_view text,
      bool             plain      = false,
      std::string_view message_id = {},
      bool             folded     = false);
    // Structured UI component emitted by a tool. `data` holds the component's
    // serialized fields; `actions` maps callback field names to opaque tokens
    // the client echoes back in a `session/action` notification.
    [[nodiscard]] json component_update(
      std::string_view kind,
      json const&      data,
      json const&      actions = json::object(),
      std::string_view id      = {},
      bool             append  = false);
    // Invoke a component callback by echoing its opaque token back to the
    // agent. `payload` is the serialized action argument (or an empty object).
    [[nodiscard]] json
    action_notification(std::string_view session_id, std::string_view token, json const& payload = json::object());
    // The session's active agent changed (e.g. `.ai.gap.plan` in chain mode).
    [[nodiscard]] json agent_changed_update(std::string_view agent);
    // The session title changed (offline derivation, AI generation or rename).
    // `source` is optional ("offline", "ai", "user").
    [[nodiscard]] json session_title_update(std::string_view title, std::string_view source = {});
    [[nodiscard]] json tool_call_update(
      std::string_view tool_call_id,
      std::string_view title,
      std::string_view name,
      std::string_view kind,
      std::string_view status,
      json const&      raw_input = json());
    // Optional metadata (`agent`, `durationMs`, `usage`) is attached when the
    // caller knows it; omitted fields keep older clients compatible.
    [[nodiscard]] json tool_call_status_update(
      std::string_view tool_call_id,
      std::string_view status,
      json const&      content     = json(),
      std::string_view agent       = {},
      std::int64_t     duration_ms = -1,
      json const&      usage       = json(),
      bool             folded      = false,
      int              exit_code   = -1);
    // Per-message metadata emitted after an assistant response completes.
    [[nodiscard]] json message_meta_update(
      std::string_view message_id,
      std::string_view agent,
      std::int64_t     duration_ms,
      json const&      usage = json(),
      std::string_view model = {});
    // Cumulative session token usage plus the latest context-window reading.
    // `context_limit == 0` means the window size is unknown. `model` is the
    // resolved model currently in use, when known.
    [[nodiscard]] json session_usage_update(
      std::int64_t     input_tokens,
      std::int64_t     output_tokens,
      std::int64_t     total_tokens,
      std::int64_t     context_tokens,
      std::int64_t     context_limit,
      std::string_view model = {});

} // namespace dana::acp
