#pragma once

// Ordinary node functions that implement the built-in agents. There is no
// agent class or registry: the table below is the complete list, and every
// generated `.ai.*` / `.chat.*` descriptor points at one of these functions or
// at the dispatcher node.

#include "../runtime/co_task.hpp"

#include <span>
#include <string_view>

namespace dana {
    struct basic_context;
}

namespace dana::agents {

    struct [[nodiscard]] agent_node_info {
        std::string_view name;
        std::string_view description;
        node_task (*fn)(basic_context&) = nullptr;
    };

    [[nodiscard]] std::span<agent_node_info const> agent_nodes() noexcept;
    [[nodiscard]] agent_node_info const*           find_agent_node(std::string_view name) noexcept;

    node_task plain_node(basic_context& ctx);
    node_task plan_node(basic_context& ctx);
    node_task build_node(basic_context& ctx);
    node_task explore_node(basic_context& ctx);
    node_task dispatch_agent_node(basic_context& ctx);

    // Run a named agent node against `ctx`; throws usage_error for an unknown
    // name. Used by the dispatcher node, `--agent` overrides and `subagent`.
    node_task invoke_agent_node(std::string_view name, basic_context& ctx);

} // namespace dana::agents
