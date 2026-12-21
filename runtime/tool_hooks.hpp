#pragma once

// The per-run context handed to a tool's execution hooks. A tool owns its own
// loop behavior through descriptor callbacks (guard, after-call, after-batch,
// repeat key); the agent loop only invokes them generically and never names a
// tool. Hook state lives for one run in this map, keyed by the tool that owns
// it, and never leaks into facts or the session store.

#include "catalog_context.hpp"

#include <any>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

namespace dana {

    struct basic_context;

    struct [[nodiscard]] tool_hook_context {
        basic_context const*   chain   = nullptr;
        catalog_context const* catalog = nullptr;
        // Per-run state. Mutable because hooks receive the context by const&.
        mutable std::unordered_map<std::string, std::any> state;
    };

    // Shared state between `read`/`write` (which record what was read) and
    // `edit` (which refuses a blind line edit until the file was read).
    struct [[nodiscard]] file_read_state {
        std::unordered_map<std::string, std::string> versions;
        std::unordered_set<std::string>              seen_instructions;
        bool                                         instructions_seeded = false;
    };

    template <typename T>
    [[nodiscard]] T& hook_state(tool_hook_context const& ctx, std::string_view key) {
        auto& slot = ctx.state[std::string(key)];
        if (!slot.has_value()) {
            slot = T{};
        }
        return std::any_cast<T&>(slot);
    }

    inline constexpr std::string_view kFileReadStateKey = "file_read";

    [[nodiscard]] inline file_read_state& file_read_state_for(tool_hook_context const& ctx) {
        return hook_state<file_read_state>(ctx, kFileReadStateKey);
    }

} // namespace dana
