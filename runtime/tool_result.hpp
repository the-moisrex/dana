#pragma once

// The canonical result of executing one tool call.
//
// This is the single result type every transport consumes: a native provider
// `tool_calls` entry and a text-extracted fenced call both resolve to a
// `tool_call::call` and both produce this. `ok()` is defined in terms of the
// typed `error`, never a metadata key: a permission denial and a rate limit must
// not look alike to a retry switch. The struct is a pure data carrier; its
// predicates are free functions so it stays an aggregate.
//
// `value` is a three-way distinction, which is why it is `optional`:
//   nullopt            -> no structured value
//   optional{nullptr}  -> the structured value IS JSON null
//   optional{json}     -> the structured value is `json`

#include <nlohmann/json.hpp>
#include <optional>
#include <string>

namespace dana {

    // Why a call failed. A caller switches on this, not on an exit code or a
    // message substring.
    enum struct [[nodiscard]] error_kind : unsigned char {
        none,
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

    [[nodiscard]] std::string_view to_string(error_kind value) noexcept;

    // todo: merge execution state and error_kind into one single enum.
    enum struct [[nodiscard]] execution_state : unsigned char {
        completed,
        running, // a background job started; value/metadata carry the handle
    };

    struct [[nodiscard]] tool_result {
        execution_state state = execution_state::completed;

        std::optional<nlohmann::json> value;   // see the three-way note above
        std::string                   content; // model-facing text
        nlohmann::json                metadata = nlohmann::json::object();

        // todo: merge error, and exit code into one single std::int32_t value, and use to_string(...) or something like that for the error_message if possible (if we're putting custom error messages, then we should keep the error message, if not, a general integer can carry all needed information).
        error_kind  error = error_kind::none;
        std::string error_message;
        std::string call_id; // ties the result to its call
        std::string name;
        int         exit_code = 0;
    };

    // True when the call completed without a typed error.
    [[nodiscard]] bool ok(tool_result const& result) noexcept;

    // True when the call started a background job rather than completing.
    [[nodiscard]] bool running(tool_result const& result) noexcept;

} // namespace dana
