#pragma once

// Shared accessor for saved AI conversations.
//
// `.handoff` and any future consumer read conversations through this narrow
// interface instead of reaching into `ai::state` or the session tables
// directly. Today provider chats live in `ai_conversation` and ACP/TUI chats
// live in `session`/`message`; both normalize to ordered user/assistant turns
// plus provider/model metadata so the storage layout can move later without
// rewriting callers.

#include "state.hpp"

#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace dana::ai::conversation_store {

    struct [[nodiscard]] turn {
        std::string role; // "user" | "assistant"
        std::string text;
    };

    struct [[nodiscard]] conversation {
        std::string       provider;
        std::string       model;
        std::string       conversation_id;
        std::vector<turn> turns;
    };

    // Normalize the legacy `{role, text}` history array.
    [[nodiscard]] std::vector<turn> turns_from_history(nlohmann::json const& history);

    // Normalize a structured API transcript: keep user/assistant text, skip
    // tool/system messages, and flatten content-part arrays.
    [[nodiscard]] std::vector<turn> turns_from_messages(nlohmann::json const& messages);

    // Normalize a saved provider record. The text history wins when present;
    // otherwise the structured messages are used.
    [[nodiscard]] std::vector<turn> turns_from_record(state::conversation_record const& record);

    // Load a provider conversation (this terminal's scope by default, the
    // globally newest one when `global` is true).
    [[nodiscard]] std::optional<conversation>
    load_provider(std::string_view provider, bool global = false, double max_age = state::kMaxAge);

    // Load a durable session (ACP/TUI) by session id.
    [[nodiscard]] std::optional<conversation> load_session(std::string_view session_id);

} // namespace dana::ai::conversation_store
