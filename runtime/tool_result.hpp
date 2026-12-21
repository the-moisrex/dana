#pragma once

// The canonical result of executing one tool call.
//
// This is the single result type every transport consumes: a native provider
// `tool_calls` entry and a text-extracted fenced call both resolve to a
// `tool_call::call` and both produce this. `ok()` is defined in terms of the
// typed `status`, never a metadata key: a permission denial and a rate limit
// must not look alike to a retry switch. The struct is a pure data carrier; its
// predicates are free functions so it stays an aggregate.
//
// `value` is a three-way distinction, which is why it is `optional`:
//   nullopt            -> no structured value
//   optional{nullptr}  -> the structured value IS JSON null
//   optional{json}     -> the structured value is `json`

#include <cstdint>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <string_view>

namespace dana {

    // The single outcome of a call: success, a background job that started, or
    // one typed failure. A caller switches on this, not on an exit code or a
    // message substring.
    enum struct [[nodiscard]] tool_status : std::uint8_t {
        ok,                        // completed without a typed error
        running,                   // a background job started; value/metadata carry the handle
        invalid_arguments,         // fix the call; not retryable
        unknown_tool,              // tool name not found; not retryable
        permission_denied,         // surface to the user; not retryable
        cancelled,                 // the user said no; stop
        timeout,                   // retry with backoff
        transient_failure,         // retry with backoff
        invalid_structured_output, // re-prompt with feedback
        resource_exhausted,        // retry with a larger budget or abort
        internal_error,            // abort
        unavailable,               // the tool exists but is not usable here
    };

    // The machine token (`invalid_arguments`), for logs and retry switches.
    [[nodiscard]] std::string_view to_string(tool_status value) noexcept;

    // A short human phrase (`invalid arguments`) for a message with no custom
    // detail of its own.
    [[nodiscard]] std::string_view default_message(tool_status value) noexcept;

    // The process exit code that represents this status when a caller needs to
    // propagate or render one.
    [[nodiscard]] int to_exit_code(tool_status value) noexcept;

    struct [[nodiscard]] tool_result {
        tool_status status = tool_status::ok;

        std::optional<nlohmann::json> value;   // see the three-way note above
        std::string                   content; // model-facing text
        nlohmann::json                metadata = nlohmann::json::object();

        // Custom failure detail. Empty means `default_message(status)`.
        std::string error_message;
        std::string call_id; // ties the result to its call
        std::string name;
        // The tool asks the TUI to fold its output by default.
        bool folded = false;
    };

    // True when the call did not fail: it completed or started a background job.
    [[nodiscard]] bool ok(tool_result const& result) noexcept;

    // True when the call started a background job rather than completing.
    [[nodiscard]] bool running(tool_result const& result) noexcept;

} // namespace dana
