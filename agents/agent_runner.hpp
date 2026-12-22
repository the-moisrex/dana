#pragma once

// Shared turn-loop driver for the tool-using built-in agents. Each agent owns
// its instructions and toolset; this helper runs the common session loop.

#include "../runtime/co_task.hpp"

namespace dana::agents {

    struct agent_session;

    [[nodiscard]] node_task run_agent_loop(agent_session& session);

} // namespace dana::agents
