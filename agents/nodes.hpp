#pragma once

// Ordinary node functions that implement the built-in agents. There is no
// agent class or registry: the table below is the complete list, and every
// generated `.ai.*` / `.chat.*` descriptor points at one of these functions or
// at the dispatcher node.

#include "../runtime/co_task.hpp"
#include "agent_flags.hpp"

#include <span>
#include <string_view>

namespace dana::agents {

    struct [[nodiscard]] agent_node_info {
        std::string_view name;
        std::string_view description;
        node_task (*fn)(agent_flags) = nullptr;
    };

    [[nodiscard]] std::span<agent_node_info const> agent_nodes() noexcept;
    [[nodiscard]] agent_node_info const*           find_agent_node(std::string_view name) noexcept;

    node_task plain_node(agent_flags flags);
    node_task plan_node(agent_flags flags);
    node_task build_node(agent_flags flags);
    node_task explore_node(agent_flags flags);
    node_task dispatch_agent_node();

    // Run the agent selected by `flags.agent` against the ambient context;
    // throws usage_error for an unknown name. Used by the dispatcher node and
    // `subagent`.
    node_task invoke_agent_node(agent_flags flags);

} // namespace dana::agents
