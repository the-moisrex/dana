#pragma once

// MCP base protocol: newline-delimited JSON-RPC 2.0 over stdio.
//
// MCP's stdio transport frames one JSON object per line (unlike LSP's
// Content-Length headers). The decoder is incremental and bounded: a server that
// never terminates a line, or sends an oversized one, is reported as an error
// instead of growing the buffer without limit.

#include <cstddef>
#include <cstdint>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <string_view>

namespace dana::mcp {

    using nlohmann::json;

    // The protocol revisions this implementation speaks. The server echoes the
    // client's requested version when it is one of these, else its newest.
    inline constexpr std::string_view kProtocolVersion = "2025-03-26";
    inline constexpr std::string_view kLegacyVersion   = "2024-11-05";

    // The largest single message we accept.
    inline constexpr std::size_t kMaxMessageSize = std::size_t{64} * 1024U * 1024U;

    // JSON-RPC 2.0 error codes.
    inline constexpr int kParseError     = -32'700;
    inline constexpr int kInvalidRequest = -32'600;
    inline constexpr int kMethodNotFound = -32'601;
    inline constexpr int kInvalidParams  = -32'602;
    inline constexpr int kInternalError  = -32'603;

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

} // namespace dana::mcp
