#pragma once

// Generated `.ai.*` / `.chat.*` prompt names. Names are built once at startup
// from the provider × agent cross-product; the registry sees them like any other
// prompt, so `parse_chain`, completion and `.tools` need no changes.

#include <cstdint>
#include <string_view>

namespace dana::agents {

    // The transport a generated name selects.
    enum struct [[nodiscard]] agent_mode : std::uint8_t {
        ai,
        chat,
    };

    [[nodiscard]] constexpr std::string_view to_string(agent_mode value) noexcept {
        return value == agent_mode::ai ? "ai" : "chat";
    }

    // The three parts of a generated name: `ai.gap.build` -> {ai, gap, build},
    // `ai.gap` -> {ai, gap, plain}, `ai.plan` -> {ai, "", plan}. Every field
    // borrows from the parsed name, which outlives the struct.
    struct [[nodiscard]] agent_prompt_name {
        agent_mode mode = agent_mode::ai;
        // The provider token as written, or empty for a providerless name. It is
        // the lookup key the dispatcher resolves against the provider registry.
        std::string_view provider;
        // The agent name, defaulting to "plain". The name is the registry key; an
        // unknown name is reported when the agent is created.
        std::string_view agent;
    };

    [[nodiscard]] agent_prompt_name parse_agent_prompt(std::string_view name);

    // Register the generated names. Idempotent; call before `parse_chain`.
    void register_agent_prompts();

} // namespace dana::agents
