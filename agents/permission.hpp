#pragma once

// The permission boundary has two owners:
//
//   * the agent owns its own hard predicate and any rules it needs (e.g. a
//     read-only agent refusing edits and mutating shell commands);
//   * the transport owns the user's approval flow (the TTY prompt, an ACP
//     request, the "always" persistence hook and the interactive question
//     channel).
//
// `build_user_policy` layers the user/project permission files and saved
// grants over the default policy; `compose_gate` joins the agent's gate with
// the transport callbacks into the resolved policy the loop evaluates.

#include "../runtime/permission.hpp"
#include "../runtime/question.hpp"
#include "../runtime/tool_call.hpp"

#include <functional>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace dana {
    struct basic_context;
}

namespace dana::agents {

    // The agent's own execution boundary. Empty predicate allows every call;
    // the global policy engine stays the second gate.
    struct [[nodiscard]] permission_gate {
        // Returning false with a reason rejects the call.
        std::function<bool(tool_call::call const&, std::string&)> predicate;
        // The agent's own ruleset, composed over the default policy before
        // saved grants. A read-only agent uses this to widen a default for
        // tools its predicate already guards (for example read-only `cli`).
        std::vector<permission::rule> rules;
    };

    // The transport's approval flow.
    struct [[nodiscard]] transport_policy {
        // The transport's approval callback (`tty_ask` for the CLI, an ACP
        // request for the editor, a reject for an unattended run).
        permission::ask_fn ask;
        // Persist the save patterns of an "always" answer.
        std::function<void(permission::request const&)> on_always;
        // The interactive channel for the `question` tool.
        question::ask_fn ask_question;
    };

    // The fully composed gate the tool executor consumes.
    struct [[nodiscard]] resolved_permission {
        permission_gate                                 gate;
        std::shared_ptr<permission::policy const>       policy;
        permission::ask_fn                              ask;
        std::function<void(permission::request const&)> on_always;
        question::ask_fn                                ask_question;
    };

    // True when the gate's own predicate accepts the call. An empty predicate
    // allows every call; the global policy engine is the second gate.
    [[nodiscard]] inline bool allow(permission_gate const& gate, tool_call::call const& call, std::string& reason) {
        return !gate.predicate || gate.predicate(call, reason);
    }

    // The semantic policy for an agent turn: routine work is allowed, `.env`
    // reads and access outside the workspace ask, and a project-scoped "always"
    // grant is a fallback that can only settle an ask (never widen a deny or
    // override an allow). User and project permission files are layered over the
    // defaults, then the agent's own rules.
    [[nodiscard]] permission::policy build_user_policy(basic_context const&              v,
                                                       std::span<permission::rule const> agent_rules = {});

    // Join the agent's gate with the transport's callbacks and the user policy.
    [[nodiscard]] resolved_permission
    compose_gate(permission_gate agent, transport_policy transport, basic_context const& chain);

} // namespace dana::agents
