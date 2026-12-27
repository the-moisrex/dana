#pragma once

// HTTP transport for the providers: streaming lines/chunks, JSON requests and
// multipart uploads.  Uses libcurl-impersonate when available so the TLS
// fingerprint matches the browser session the sites expect; falls back to the
// system libcurl otherwise.

#include "../core/strings.hpp"
#include "../runtime/cancel.hpp"
#include "../runtime/co_task.hpp"

#include <functional>
#include <nlohmann/json_fwd.hpp>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace dana {
    class executor;
} // namespace dana

namespace dana::ai {

    struct [[nodiscard]] http_error : std::runtime_error {
        http_error(int status, std::string body, std::string_view message)
          : std::runtime_error(std::string(message)),
            status_(status),
            body_(std::move(body)) {}

        [[nodiscard]] int status() const {
            return status_;
        }

        [[nodiscard]] std::string_view body() const {
            return body_;
        }

      private:
        int         status_ = 0;
        std::string body_;
    };

    struct [[nodiscard]] http_request {
        std::string                                      url;
        std::string                                      method = "GET";
        std::vector<std::pair<std::string, std::string>> headers;
        std::optional<std::string>                       json_body;
        std::optional<std::string>                       body;
        std::string                                      content_type;
        long                                             timeout_seconds = 600;
        // Resilience knobs. A value of 0 (timeouts) or -1 (retries) means "use the
        // environment/default", so a caller can override per request.
        long connect_timeout_seconds                                     = 0; // default 15
        long stall_timeout_seconds                                       = 0; // default 300 (1 byte/s low-speed window)
        int  retries                                                     = -1; // default PROMPT_AI_RETRIES or 3
        long retry_base_ms        = -1; // default PROMPT_AI_RETRY_DELAY_MS or 500
        long retry_max_ms         = -1; // default PROMPT_AI_RETRY_MAX_DELAY_MS or 8000
        // Keep retrying recoverable transport failures until the request
        // succeeds or the process is interrupted. Used by the chat sinks so a
        // dropped VPN link or a flaky edge never ends a conversation.
        bool        retry_forever = false;
        std::string impersonate   = "firefox";
        bool        debug         = false;
    };

    struct [[nodiscard]] http_response {
        int                                              status = 0;
        std::string                                      body;
        std::vector<std::pair<std::string, std::string>> headers;
    };

    using line_callback  = std::function<void(std::string_view)>;
    using chunk_callback = std::function<void(std::string_view)>;

    // Installs a cancellation predicate for HTTP transfers on the current
    // thread. While active, libcurl aborts a running transfer promptly when the
    // predicate returns true. Nested guards restore the previous predicate.
    class [[nodiscard]] http_cancel_guard {
      public:
        explicit http_cancel_guard(std::function<bool()> check);
        ~http_cancel_guard();

        http_cancel_guard(http_cancel_guard const&)            = delete;
        http_cancel_guard& operator=(http_cancel_guard const&) = delete;

      private:
        std::function<bool()> previous_;
    };

    // Streaming requests.  A status >= 400 is read to completion and thrown as
    // http_error (the body carries the site's own reason).
    http_response stream_lines(http_request const& request, line_callback const& on_line);
    http_response stream_chunks(http_request const& request, chunk_callback const& on_chunk);

    // Non-streaming requests.
    http_response perform(http_request const& request);

    // Async variants driven by the single-threaded event loop (libcurl multi
    // integrated through CURLMOPT_SOCKETFUNCTION/CURLMOPT_TIMERFUNCTION).
    // Retries use executor timers; cancellation removes the multi handle.
    [[nodiscard]] co_task<http_response>
    perform_async(executor& exec, http_request const& request, cancel_token cancel = {});
    [[nodiscard]] co_task<http_response> stream_chunks_async(
      executor&             exec,
      http_request const&   request,
      chunk_callback const& on_chunk,
      cancel_token          cancel = {});
    [[nodiscard]] co_task<http_response> stream_lines_async(
      executor&            exec,
      http_request const&  request,
      line_callback const& on_line,
      cancel_token         cancel = {});
    nlohmann::json request_json(http_request const& request);
    std::string    request_text(http_request const& request);

    // Send a raw body and return (status, body) without decoding; errors are not
    // thrown (pre-signed blob uploads need the status).
    std::pair<int, std::string> request_raw(http_request const& request);

    // Whether an error looks like a rate limit, timeout or flaky edge.
    bool is_transient(std::string_view message);

    // Whether an error looks like a transport-level failure (DNS, connect, reset,
    // TLS, stalled transfer) rather than the site rejecting the request.  Used to
    // decide whether retrying the whole turn is worth it.
    bool is_network_failure(std::string_view message);

    // The payload of each SSE `data:` line (ignoring comments/blanks).
    std::vector<std::string> sse_payloads(text::string_views lines);

    // Build a multipart/form-data body.  A field whose value has `filename` set is
    // a file part.
    struct [[nodiscard]] multipart_field {
        std::string      name;
        std::string      value;
        std::string      filename;
        std::string_view content_type; // mime type
    };

    std::string encode_multipart(std::vector<multipart_field> const& fields, std::string& content_type);

    // True when the linked libcurl is the impersonating build.
    bool have_impersonate();

} // namespace dana::ai
