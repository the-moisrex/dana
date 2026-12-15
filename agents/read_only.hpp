#pragma once

// Shared building blocks for the read-only agents (`plan` and `explore`): the
// toolset they advertise and the hard permission gate they enforce. Catalog
// omission is token economy; the gate is the actual boundary.

#include "permission.hpp"
#include "toolset.hpp"

#include <string_view>

namespace dana::agents {

    // `search_only` is the explore variant: it also hides `question`, `subagent`
    // and `todowrite`.
    [[nodiscard]] toolset read_only_toolset(bool search_only);

    // The read-only gate: denies mutation tools and non-read-only shell commands,
    // widens shell/external-directory access for the read-only commands it does
    // allow, and denies subagents. `agent_name` appears in the rejection reason.
    [[nodiscard]] permission_gate read_only_gate(std::string_view agent_name);

} // namespace dana::agents
