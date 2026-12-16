#pragma once

// The shared agent loop: open the transport, apply the session's tool filter,
// build the prompt, compose permissions, install the tool hooks, drive the turn
// driver and map the result. An agent describes what it wants through
// `loop_spec`; it may also bypass this helper and orchestrate its own phases.

#include "agent.hpp"
#include "permission.hpp"
#include "request.hpp"
#include "toolset.hpp"

#include <string>

namespace dana::agents {

    /// Description of an agent's run for the shared loop: its tools,
    /// instructions, permission gate, capability grant and turn policy.
    struct [[nodiscard]] loop_spec {
        // The agent's advertised tools before the session's `--read-only` / `--tools` flags are applied.
        toolset tools;
        // The agent's instruction block (the agent may pick a native vs chat variant from `request.provider`).
        std::string instructions;
        // The agent's own execution boundary and rules.
        permission_gate permission;
        // The capability mask this agent grants to its tools. The effective
        // mask is intersected with the parent run's grant, so a child agent
        // cannot widen what the caller allowed.
        access granted   = access::all;
        // One provider turn, no tools, no prompt (the plain sink).
        bool single_turn = false;
        // The chat fallback model; empty falls back to `request.config`.
        std::string fallback_model;
        // What happens when a turn makes no tool call.
        turn_policy policy;
    };

    /// Run the shared agent loop for `spec`: open the transport, build prompts
    /// and tools, execute tool batches and return the folded result.
    [[nodiscard]] agent_result run_agent_loop(agent_request& request, loop_spec spec);

    /**
     * The standard chat policy: refusal retries, no-action nudging and the DONE completion marker.
     * `nudge_on_no_action` is true when the effective toolset can edit files.
     */
    [[nodiscard]] turn_policy standard_turn_policy(bool nudge_on_no_action, int refusal_retries = 3);

} // namespace dana::agents
