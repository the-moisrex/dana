#pragma once

// Durable structured-transcript helpers.
//
// The API transport keeps a canonical OpenAI-style message array:
//
//   {role: "user",      content: "..."}
//   {role: "assistant", content: "...", tool_calls: [{id, type, function}]}
//   {role: "tool",      tool_call_id: "...", content: "..."}
//
// These helpers make that array safe to persist and resume: repair an
// interrupted turn (an assistant `tool_calls` message with no results), trim it
// without orphaning a tool result, and report which call ids are already
// answered so a resumed turn never re-executes them.

#include <cstddef>
#include <nlohmann/json_fwd.hpp>
#include <string>
#include <vector>

namespace dana::ai::transcript {

    /**
     * True when `messages` is an array of objects each carrying a string `role`.
     * Used to accept a durable transcript and reject a malformed/legacy blob.
     */
    [[nodiscard]] bool is_structured(nlohmann::json const& messages);

    /**
     * Append a synthetic `role: tool` result for every call id of an assistant `tool_calls` message that
     * has no matching tool message.
     * This is how an interrupted turn is made valid again: the call is recorded as answered
     * (so it is not re-executed) but marked as not completed.
     * Messages that are already consistent are returned unchanged.
     */
    [[nodiscard]] nlohmann::json repair(nlohmann::json messages);

    /**
     * Keep at most `max` trailing messages. Leading `role: tool` entries are
     * dropped so a kept result never loses the assistant call it answers.
     */
    [[nodiscard]] nlohmann::json trim(nlohmann::json messages, std::size_t max);

    /// Every call id that already has a `role: tool` result in the transcript.
    [[nodiscard]] std::vector<std::string> answered_call_ids(nlohmann::json const& messages);

} // namespace dana::ai::transcript
