#pragma once

// Generated `.ai.*` / `.chat.*` prompt names. Names are built once at startup
// from the provider × agent cross-product; the registry sees them like any other
// prompt, so `parse_chain`, completion and `.tools` need no changes.

#include <cstdint>
#include <string_view>

namespace dana::agents {

    // Environment variable carrying the active session agent into a chain child
    // process. An agent prompt without an explicit suffix resolves to it.
    inline constexpr char const kActiveAgentEnv[] = "DANA_ACTIVE_AGENT";

    // The transport a generated name selects.
    enum struct [[nodiscard]] agent_mode : std::uint8_t {
        ai,
        chat,
    };

    [[nodiscard]] constexpr std::string_view to_string(agent_mode const value) noexcept {
        return value == agent_mode::ai ? "ai" : "chat";
    }

    // The three parts of a generated name: `ai.gap.build` -> {ai, gap, build},
    // `ai.gap` -> {ai, gap, ""}, `ai.plan` -> {ai, "", plan}. Every field
    // borrows from the parsed name, which outlives the struct.
    struct [[nodiscard]] agent_prompt_name {
        agent_mode mode = agent_mode::ai;
        // The provider token as written, or empty for a providerless name. It is
        // the lookup key the dispatcher resolves against the provider registry.
        std::string_view provider;
        // The explicit agent name, or empty when the name omitted one. An omitted
        // agent resolves to the active session agent, then `plain`.
        std::string_view agent;
        // True when the name itself selected an agent (`.ai.gap.plan` or
        // `.ai.plan`), false for a bare provider name (`.ai.gap`).
        bool agent_explicit = false;
    };

    [[nodiscard]] agent_prompt_name parse_agent_prompt(std::string_view name);

    // True for a generated `.ai.*` / `.chat.*` prompt name (including the bare
    // provider sinks and the special `.reply`/`.debate` names).
    [[nodiscard]] bool is_agent_prompt_name(std::string_view name) noexcept;

    // Register the generated names. Idempotent; call before `parse_chain`.
    void register_agent_prompts();

} // namespace dana::agents
