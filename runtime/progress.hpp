#pragma once

// Typed progress events reported by tools/agents to the enclosing transport.
//
// A chain run carries a `chain_scope` whose `on_progress` callback receives
// these events. The CLI ignores them; ACP translates them into session updates.
// Keeping them as C++ types avoids a JSON-over-socket bridge between a chain
// and its parent.

#include <nlohmann/json.hpp>
#include <string>
#include <string_view>
#include <variant>

namespace dana {

    struct [[nodiscard]] tool_start_event {
        std::string    call_id;
        std::string    name;
        std::string    title;
        nlohmann::json input = nlohmann::json::object();
    };

    struct [[nodiscard]] tool_end_event {
        std::string call_id;
        std::string name;
        std::string output;
        int         exit_code = 0;
        bool        succeeded = true;
        bool        folded    = false;
    };

    struct [[nodiscard]] output_folded_event {
        bool folded = false;
    };

    struct [[nodiscard]] thinking_event {
        std::string text;
    };

    struct [[nodiscard]] agent_selected_event {
        std::string name;
    };

    struct [[nodiscard]] usage_event {
        nlohmann::json data = nlohmann::json::object();
    };

    struct [[nodiscard]] model_event {
        std::string provider;
        std::string model;
    };

    using progress_event =
      std::variant<tool_start_event,
                   tool_end_event,
                   output_folded_event,
                   thinking_event,
                   agent_selected_event,
                   usage_event,
                   model_event>;

} // namespace dana
