#include "nodes.hpp"

#include "../runtime/co_task.hpp"
#include "../runtime/errors.hpp"
#include "agent_flags.hpp"

#include <array>
#include <span>
#include <string>
#include <string_view>
#include <utility>

namespace dana::agents {

    node_task dispatch_agent_node() {
        auto flags = parse_agent_flags();
        co_await invoke_agent_node(std::move(flags));
    }

    node_task invoke_agent_node(agent_flags flags) {
        auto const* const info = find_agent_node(flags.agent);
        if (info == nullptr) {
            throw usage_error{"ai.agent: unknown agent '" + flags.agent + "'\n"};
        }
        co_await info->fn(std::move(flags));
    }

    std::span<agent_node_info const> agent_nodes() noexcept {
        static constexpr std::array<agent_node_info, 4> kNodes{
          {
           {.name = "plain", .description = "One turn, no tools", .fn = &plain_node},
           {.name = "plan", .description = "Read-only planning agent", .fn = &plan_node},
           {.name = "build", .description = "Full coding agent with read/write tools", .fn = &build_node},
           {.name = "explore", .description = "Read-only search specialist", .fn = &explore_node},
           },
        };
        return kNodes;
    }

    agent_node_info const* find_agent_node(std::string_view const name) noexcept {
        for (auto const& node : agent_nodes()) {
            if (node.name == name) {
                return &node;
            }
        }
        return nullptr;
    }

} // namespace dana::agents
