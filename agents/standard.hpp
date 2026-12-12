#pragma once

// The shared implementation of the standard agentic loop. `plan` and `build`
// differ only in their instructions, toolset and permission gate, so they both
// delegate here. This is a free function, not a base class: an agent that needs
// something else overrides `run` and composes the same objects itself.

#include "agent.hpp"
#include "turn_loop.hpp"

#include <string>

namespace dana::agents {

    struct [[nodiscard]] standard_options {
        loop_options loop;
        std::string  instructions;
    };

    [[nodiscard]] task<agent_result> run_standard(agent_context& ctx, standard_options options);

} // namespace dana::agents
