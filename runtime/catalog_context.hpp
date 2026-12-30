#pragma once

// The context a catalog decision may read: which session is asking, where the
// workspace is, and the chain/session facts. It is deliberately small and owns
// its strings, so a `tool_summary_fn` / `tool_available_fn` can receive a
// temporary without dangling. `prior` is a borrowed pointer whose lifetime the
// caller owns (it is always a context's prior facts or a session's own facts);
// it is a pointer rather than a reference so the struct stays a plain aggregate.

#include "access.hpp"
#include "facts.hpp"
#include "question.hpp"

#include <string>

namespace dana {

    struct basic_context;

    struct [[nodiscard]] catalog_context {
        std::string  session_id;                        // empty for a plain chain invocation
        std::string  workspace;                         // absolute path
        facts const* prior                   = nullptr; // borrowed; the caller owns the lifetime
        // The invocation context the call is running under. A tool that runs a
        // nested prompt (a subagent) uses it; null in a standalone executor test.
        basic_context const* chain           = nullptr;
        // The interactive channel for the `question` tool. Null when the caller
        // has no way to ask (an unattended run), which makes the tool cancel.
        question::ask_fn const* ask_question = nullptr;
        // The capability mask the catalog is being built for. A tool whose
        // `required` mask is not covered is omitted from the catalog.
        access granted                       = access::all;
        // Whether the prompt should ask for a one-sentence `_description`
        // annotation on `cli` calls (from `cli_description` in config).
        bool cli_description                 = true;
    };

    // True when the session's `tool_extra` fact names `tool`. A tool whose
    // availability depends on the session (e.g. `clang-tidy`) uses this so the
    // catalog and the executor agree on the same condition.
    [[nodiscard]] inline bool tool_extra_contains(catalog_context const& ctx, std::string_view tool) {
        return ctx.prior != nullptr && list_contains(ctx.prior->get(fact_keys::tool_extra), tool);
    }

} // namespace dana
