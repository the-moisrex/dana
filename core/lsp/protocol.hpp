#pragma once

// LSP base protocol: Content-Length framed JSON-RPC 2.0 messages.
//
// The decoder is incremental: feed it whatever the transport read and pop one
// complete message at a time. A malformed header or body is remembered as an
// error so the caller can report it instead of silently dropping the stream.

#include <cstdint>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <string_view>

namespace dana::lsp {

    using nlohmann::json;

    // The largest message body we accept. A language server that sends more is
    // broken; refusing it keeps a bad Content-Length from exhausting memory.
    inline constexpr std::size_t max_message_size = std::size_t{64} * 1024U * 1024U;

    [[nodiscard]] std::string encode_message(json const& message);

    class [[nodiscard]] message_decoder {
      public:
        void feed(std::string_view data);

        // The next complete message, or nullopt when more bytes are needed.
        [[nodiscard]] std::optional<json> next();

        [[nodiscard]] bool               failed() const;
        [[nodiscard]] std::string const& error() const;

      private:
        std::string m_buffer;
        std::string m_error;
    };

    [[nodiscard]] json make_request(std::int64_t id, std::string_view method, json params = json::object());
    [[nodiscard]] json make_notification(std::string_view method, json params = json::object());
    [[nodiscard]] json make_response(std::int64_t id, json result);
    [[nodiscard]] json make_error_response(std::int64_t id, int code, std::string_view message);

} // namespace dana::lsp
