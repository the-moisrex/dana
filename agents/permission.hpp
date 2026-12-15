#pragma once

// The agent's own execution gate, run before the global policy engine. An agent
// composes the predicate it needs; the policy engine stays the second gate.
//
// The gate also carries the semantic permission policy the loop evaluates for
// every call: an `(action, resource)` rule set plus the transport's approval
// callback and the persistence hook for an "always" answer. The predicate is
// the agent's *own* boundary (e.g. a plan agent refusing edits); the policy is
// the user's boundary.

#include "../runtime/permission.hpp"
#include "../runtime/question.hpp"
#include "../runtime/tool_call.hpp"

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace dana::agents {

    // The agent's execution gate. `predicate` is the agent's own hard boundary;
    // the policy, rules and callbacks carry the user's approval flow. The loop
    // consults `allow` first and the global policy engine second.
    struct [[nodiscard]] permission_gate {
        // Returning false with a reason rejects the call. Empty allows every call.
        std::function<bool(tool_call::call const&, std::string&)> predicate;

        // The semantic policy. Null keeps the legacy command policy engine.
        std::shared_ptr<permission::policy const> policy;
        // The agent's own ruleset, composed over the default policy before
        // saved grants. A read-only agent uses this to widen a default for
        // tools its predicate already guards (for example read-only `cli`).
        std::vector<permission::rule> rules;
        // The transport's approval callback (`tty_ask` for the CLI, an ACP
        // request for the editor, a reject for an unattended run).
        permission::ask_fn ask;
        // Persist the save patterns of an "always" answer.
        std::function<void(permission::request const&)> on_always;
        // The interactive channel for the `question` tool.
        question::ask_fn ask_question;
    };

    // True when the gate's own predicate accepts the call. An empty predicate
    // allows every call; the global policy engine is the second gate.
    [[nodiscard]] inline bool allow(permission_gate const& gate, tool_call::call const& call, std::string& reason) {
        return !gate.predicate || gate.predicate(call, reason);
    }

} // namespace dana::agents
