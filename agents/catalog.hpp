#pragma once

// The tool catalog an agent advertises, shared by the text and native
// transports. The catalog is built from the prompt registry; the agent only
// chooses a `toolset`.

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

    // The first message. `include_setup` adds the instructions, workspace header,
    // rules and AGENTS.md; `include_catalog` adds the text catalog.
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

} // namespace dana::agents
