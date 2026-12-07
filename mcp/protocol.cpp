#include "protocol.hpp"

#include <string>
#include <string_view>
#include <utility>

namespace dana::mcp {

    namespace {

        // Strip a trailing CR so a CRLF peer is accepted too.
        [[nodiscard]] std::string_view trim_cr(std::string_view line) {
            if (!line.empty() && line.back() == '\r') {
                line.remove_suffix(1);
            }
            return line;
        }

    } // namespace

    std::string encode(json const& message) {
        std::string out = message.dump();
        out.push_back('\n');
        return out;
    }

    void message_decoder::feed(std::string_view data) {
        m_buffer.append(data);
    }

    std::optional<json> message_decoder::next() {
        if (!m_error.empty()) {
            return std::nullopt;
        }

        for (;;) {
            auto const newline = m_buffer.find('\n');
            if (newline == std::string::npos) {
                if (m_buffer.size() > kMaxMessageSize) {
                    m_error = "MCP: message exceeds the size limit";
                }
                return std::nullopt;
            }
            if (newline > kMaxMessageSize) {
                m_error = "MCP: message exceeds the size limit";
                return std::nullopt;
            }

            std::string const line = m_buffer.substr(0, newline);
            m_buffer.erase(0, newline + 1);

            std::string_view const body = trim_cr(line);
            if (body.empty()) {
                // A blank line is a keep-alive, not a message.
                continue;
            }

            json parsed = json::parse(body, nullptr, false);
            if (parsed.is_discarded()) {
                m_error = "MCP: malformed JSON body";
                return std::nullopt;
            }
            return {std::move(parsed)};
        }
    }

    bool message_decoder::failed() const {
        return !m_error.empty();
    }

    std::string const& message_decoder::error() const {
        return m_error;
    }

    json make_request(std::int64_t request_id, std::string_view method, json params) {
        return json{
          {"jsonrpc",             "2.0"},
          {     "id",        request_id},
          { "method",            method},
          { "params", std::move(params)},
        };
    }

    json make_notification(std::string_view method, json params) {
        return json{
          {"jsonrpc",             "2.0"},
          { "method",            method},
          { "params", std::move(params)},
        };
    }

    json make_response(std::int64_t request_id, json result) {
        return json{
          {"jsonrpc",             "2.0"},
          {     "id",        request_id},
          { "result", std::move(result)},
        };
    }

    json make_error_response(std::int64_t request_id, int code, std::string_view message) {
        return json{
          {"jsonrpc","2.0"                     },
          {     "id", request_id},
          {  "error",
           {
           {"code", code},
           {"message", message},
           }                    },
        };
    }

} // namespace dana::mcp
