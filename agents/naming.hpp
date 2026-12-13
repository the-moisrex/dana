#pragma once

// Generated `.ai.*` / `.chat.*` prompt names. Names are built once at startup
// from the provider × agent cross-product; the registry sees them like any other
// prompt, so `parse_chain`, completion and `.tools` need no changes.

#include <string>
#include <string_view>

namespace dana::agents {

    // The three parts of a generated name: `ai.gap.build` -> {ai, gap, build},
    // `ai.gap` -> {ai, gap, plain}, `ai.plan` -> {ai, "", plan}.
    struct [[nodiscard]] agent_prompt_name {
        // todo: mode can be an enum
        std::string mode;     // "ai" | "chat"

        // todo: why do we need this? For error or something? We should handle errors differently I think?
        std::string provider; // the token as written, or empty for a providerless name

        // todo: is using the name of the agent a good idea or can we use an integer/hash/function_ptr/... better?
        std::string agent;    // the agent name, defaulting to "plain"
    };

    [[nodiscard]] agent_prompt_name parse_agent_prompt(std::string_view name);

    // Register the generated names. Idempotent; call before `parse_chain`.
    void register_agent_prompts();

} // namespace dana::agents
