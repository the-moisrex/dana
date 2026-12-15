#pragma once

// The prompt builder: turns an agent's toolset, instructions and the chain view
// into the system/user prompt parts for the text and native transports. Tool
// usage guidance comes from each visible tool's `guidance_fn`; the builder
// never hard-codes tool-specific text.

#include "../runtime/alias.hpp"
#include "../runtime/errors.hpp"
#include "../runtime/facts.hpp"
#include "../runtime/stage.hpp"
#include "agent.hpp"
#include "toolset.hpp"

#include <nlohmann/json.hpp>
#include <string>
#include <string_view>
#include <vector>

namespace dana::agents {

    // Apply the session's `--read-only` / `--tools` flags to an agent's toolset.
    [[nodiscard]] toolset effective_toolset(toolset value, agent_config const& config);

    [[nodiscard]] std::string build_chat_catalog(view const& v, toolset const& tools, agent_config const& config);

    [[nodiscard]] std::vector<nlohmann::json>
    build_native_tools(view const& v, toolset const& tools, agent_config const& config);

    // A deterministic FNV-1a fingerprint (std::hash is not stable across builds).
    [[nodiscard]] std::string catalog_fingerprint(std::string_view catalog);

    // The system part of a native request: the agent instructions, the workspace
    // header, the shared rules and (when enabled) the AGENTS.md block. Native
    // providers send this as a real `role: system` message instead of folding it
    // into the first user turn.
    [[nodiscard]] std::string build_agent_system(
      view const&         v,
      toolset const&      tools,
      agent_config const& config,
      alias::table const& aliases,
      bool                native,
      std::string_view    instructions);

    // The user part: the text catalog (chat transports only), the task and the
    // closing edit note. `include_setup` selects the "updated catalog" header
    // used when a resumed session only needs the changed tool list.
    [[nodiscard]] std::string build_agent_user(
      view const&         v,
      toolset const&      tools,
      alias::table const& aliases,
      bool                native,
      std::string const&  catalog,
      bool                include_setup,
      bool                include_catalog);

    // The combined first message, used by chat transports and `--print-prompt`:
    // the system part (when `include_setup`) followed by the user part.
    [[nodiscard]] std::string build_agent_message(
      view const&         v,
      toolset const&      tools,
      agent_config const& config,
      alias::table const& aliases,
      bool                native,
      std::string const&  catalog,
      bool                include_setup,
      bool                include_catalog,
      std::string_view    instructions);

    // The structured first prompt: the system and user parts kept separate so a
    // native transport can send the system part as a real system message.
    struct [[nodiscard]] prompt_parts {
        std::string system;
        std::string user;
    };

    struct [[nodiscard]] prompt_input {
        view const&         chain;
        toolset const&      tools;
        agent_config const& config;
        alias::table const& aliases;
        bool                native = false;
        std::string const&  catalog;
        bool                include_setup   = true;
        bool                include_catalog = true;
        std::string_view    instructions;
    };

    [[nodiscard]] prompt_parts build_prompt(prompt_input const& input);

    // The first message of a resumed session: no setup block, and the catalog
    // only when the tool list changed on a chat transport.
    [[nodiscard]] std::string build_resume_message(
      view const&         v,
      toolset const&      tools,
      agent_config const& config,
      alias::table const& aliases,
      bool                native,
      std::string const&  catalog,
      bool                catalog_changed,
      std::string_view    instructions);

} // namespace dana::agents
