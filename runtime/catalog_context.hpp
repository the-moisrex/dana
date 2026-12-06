#pragma once

// The context a catalog decision may read: which session is asking, where the
// workspace is, and the chain/session facts. It is deliberately small and owns
// its strings, so a `tool_summary_fn` / `tool_available_fn` can receive a
// temporary without dangling. `prior` is a borrowed pointer whose lifetime the
// caller owns (it is always a `view::prior` or a session's own facts); it is a
// pointer rather than a reference so the struct stays a plain aggregate.

#include "facts.hpp"

#include <string>

namespace dana {

    struct [[nodiscard]] catalog_context {
        std::string  session_id;      // empty for a plain chain invocation
        std::string  workspace;       // absolute path
        facts const* prior = nullptr; // borrowed; the caller owns the lifetime
    };

    // True when the session's `tool_extra` fact names `tool`. A tool whose
    // availability depends on the session (e.g. `clang-tidy`) uses this so the
    // catalog and the executor agree on the same condition.
    [[nodiscard]] inline bool tool_extra_contains(catalog_context const& ctx, std::string_view tool) {
        return ctx.prior != nullptr && list_contains(ctx.prior->get(keys::tool_extra), tool);
    }

} // namespace dana
