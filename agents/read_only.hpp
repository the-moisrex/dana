#pragma once

// Shared building blocks for the read-only agents (`plan` and `explore`): the
// toolset they advertise and the hard permission gate they enforce. Catalog
// omission is token economy; the gate is the actual boundary.

#include "../runtime/access.hpp"
#include "permission.hpp"
#include "toolset.hpp"

#include <string_view>

namespace dana::agents {

    // The capability mask for a read-only agent: read access plus execution,
    // with the plan variant also allowing questions and LSP and the explore
    // variant omitting both questions and subagents. No write, network,
    // clipboard, MCP or subagent bits are granted.
    [[nodiscard]] access read_only_access(bool search_only);

    // `search_only` is the explore variant: it also hides `question`, `subagent`
    // and `todowrite`.
    [[nodiscard]] toolset read_only_toolset(bool search_only);

    // The read-only gate: denies mutation tools and non-read-only shell commands,
    // widens shell/external-directory access for the read-only commands it does
    // allow, and denies subagents. `agent_name` appears in the rejection reason.
    [[nodiscard]] permission_gate read_only_gate(std::string_view agent_name);

} // namespace dana::agents
