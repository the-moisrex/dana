#pragma once

// The normalised stream-event model shared by every provider adapter.  Each
// adapter translates its site's wire format into this flat sequence; the
// renderer, the --json emitter and the sinks only ever see this model.

#include <cstdint>
#include <functional>
#include <nlohmann/json.hpp>
#include <string>
#include <string_view>
#include <utility>

namespace dana::ai {

    enum struct [[nodiscard]] event_kind : std::uint8_t {
        thinking,        // reasoning text (DeepSeek reasoning_content, ChatGPT thoughts, …)
        text,            // the visible answer
        tool_call,       // a tool the *site* is running; display only
        model_tool_call, // a native Dana tool call the harness must execute
        usage,           // token accounting, when the provider reports it
        done,            // the stream finished normally
        error,           // a fatal problem
        raw,             // an unrecognised line (kept for --debug)
    };

    // A coarse failure class carried from provider adapters to the agent loop.
    // Agent policies react only to `context_limit` (for a fresh-chat retry);
    // everything else is surfaced as a normal failure.
    enum struct [[nodiscard]] turn_failure : std::uint8_t {
        none,
        context_limit,
        other,
    };

    struct [[nodiscard]] stream_event {
        event_kind     kind    = event_kind::text;
        turn_failure   failure = turn_failure::none;
        std::string    text;
        std::string    name;   // tool name
        std::string    status; // tool phase: start | delta | done
        std::string    args;   // tool arguments (raw JSON text)
        nlohmann::json data = nlohmann::json::object();
    };

    inline stream_event thinking(std::string_view const value) {
        stream_event event;
        event.kind = event_kind::thinking;
        event.text = std::string(value);
        return event;
    }

    inline stream_event text(std::string_view const value) {
        stream_event event;
        event.kind = event_kind::text;
        event.text = std::string(value);
        return event;
    }

    inline stream_event tool_call(
      std::string    name   = {},
      std::string    status = "delta",
      std::string    args   = {},
      nlohmann::json data   = nlohmann::json::object()) {
        stream_event event;
        event.kind   = event_kind::tool_call;
        event.name   = std::move(name);
        event.status = std::move(status);
        event.args   = std::move(args);
        event.data   = std::move(data);
        return event;
    }

    inline stream_event model_tool_call(
      std::string    id,
      std::string    name,
      std::string    args = {},
      nlohmann::json data = nlohmann::json::object()) {
        stream_event event;
        event.kind       = event_kind::model_tool_call;
        event.name       = std::move(name);
        event.args       = std::move(args);
        event.data       = std::move(data);
        event.data["id"] = std::move(id);
        return event;
    }

    inline stream_event usage(nlohmann::json data) {
        stream_event event;
        event.kind = event_kind::usage;
        event.data = std::move(data);
        return event;
    }

    inline stream_event done(std::string finish_reason = {}) {
        stream_event event;
        event.kind = event_kind::done;
        if (!finish_reason.empty()) {
            event.data["finish_reason"] = std::move(finish_reason);
        }
        return event;
    }

    inline stream_event error(std::string_view const message, turn_failure const failure = turn_failure::other) {
        stream_event event;
        event.kind    = event_kind::error;
        event.failure = failure;
        event.text    = std::string(message);
        return event;
    }

    inline stream_event raw(std::string_view const line) {
        stream_event event;
        event.kind = event_kind::raw;
        event.text = std::string(line);
        return event;
    }

    inline std::string_view kind_name(event_kind const kind) {
        switch (kind) {
            case event_kind::thinking: return "thinking";
            case event_kind::text: return "text";
            case event_kind::tool_call: return "tool_call";
            case event_kind::model_tool_call: return "model_tool_call";
            case event_kind::usage: return "usage";
            case event_kind::done: return "done";
            case event_kind::error: return "error";
            case event_kind::raw: return "raw";
        }
        return "text";
    }

    using event_sink = std::function<void(stream_event const&)>;

} // namespace dana::ai
