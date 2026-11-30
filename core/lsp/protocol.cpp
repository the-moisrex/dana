#include "protocol.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <format>
#include <string>
#include <string_view>
#include <utility>

namespace dana::lsp {

    namespace {

        [[nodiscard]] bool iequals(std::string_view left, std::string_view right) {
            if (left.size() != right.size()) {
                return false;
            }
            for (std::size_t i = 0; i < left.size(); ++i) {
                auto const a = static_cast<unsigned char>(left[i]);
                auto const b = static_cast<unsigned char>(right[i]);
                if (std::tolower(a) != std::tolower(b)) {
                    return false;
                }
            }
            return true;
        }

        [[nodiscard]] std::string_view trim(std::string_view text) {
            while (!text.empty() && (text.front() == ' ' || text.front() == '\t')) {
                text.remove_prefix(1);
            }
            while (!text.empty() && (text.back() == ' ' || text.back() == '\t' || text.back() == '\r')) {
                text.remove_suffix(1);
            }
            return text;
        }

    } // namespace

    std::string encode_message(json const& message) {
        std::string const body = message.dump();
        return std::format("Content-Length: {}\r\n\r\n{}", body.size(), body);
    }

    void message_decoder::feed(std::string_view data) {
        m_buffer.append(data);
    }

    std::optional<json> message_decoder::next() {
        if (!m_error.empty()) {
            return std::nullopt;
        }

        auto const header_end = m_buffer.find("\r\n\r\n");
        if (header_end == std::string::npos) {
            // A header that never terminates is a protocol error; cap the search
            // so a broken server cannot grow the buffer without bound.
            if (m_buffer.size() > 64U * 1024U) {
                m_error = "LSP header exceeds 64 KiB";
            }
            return std::nullopt;
        }

        std::size_t content_length = 0;
        bool        have_length    = false;

        std::size_t start = 0;
        while (start < header_end) {
            auto const       line_end = m_buffer.find("\r\n", start);
            std::string_view line =
              std::string_view(m_buffer).substr(start, line_end == std::string::npos ? line_end : line_end - start);
            auto const colon = line.find(':');
            if (colon != std::string_view::npos) {
                auto const name  = trim(line.substr(0, colon));
                auto const value = trim(line.substr(colon + 1));
                if (iequals(name, "Content-Length")) {
                    std::size_t parsed   = 0;
                    auto const [ptr, ec] = std::from_chars(value.data(), value.data() + value.size(), parsed);
                    if (ec != std::errc{} || ptr != value.data() + value.size()) {
                        m_error = "LSP: invalid Content-Length";
                        return std::nullopt;
                    }
                    content_length = parsed;
                    have_length    = true;
                }
            }
            if (line_end == std::string::npos) {
                break;
            }
            start = line_end + 2;
        }

        if (!have_length) {
            m_error = "LSP: missing Content-Length header";
            return std::nullopt;
        }
        if (content_length > max_message_size) {
            m_error = "LSP: message body exceeds the size limit";
            return std::nullopt;
        }

        auto const body_start = header_end + 4;
        if (m_buffer.size() < body_start + content_length) {
            return std::nullopt;
        }

        std::string body = m_buffer.substr(body_start, content_length);
        m_buffer.erase(0, body_start + content_length);

        json parsed = json::parse(body, nullptr, false);
        if (parsed.is_discarded()) {
            m_error = "LSP: malformed JSON body";
            return std::nullopt;
        }
        return std::optional<json>(std::move(parsed));
    }

    bool message_decoder::failed() const {
        return !m_error.empty();
    }

    std::string const& message_decoder::error() const {
        return m_error;
    }

    json make_request(std::int64_t id, std::string_view method, json params) {
        return json{
          {"jsonrpc",             "2.0"},
          {     "id",                id},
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

    json make_response(std::int64_t id, json result) {
        return json{
          {"jsonrpc",             "2.0"},
          {     "id",                id},
          { "result", std::move(result)},
        };
    }

    json make_error_response(std::int64_t id, int code, std::string_view message) {
        return json{
          {"jsonrpc",                                  "2.0"},
          {     "id",                                     id},
          {  "error", {{"code", code}, {"message", message}}},
        };
    }

} // namespace dana::lsp
