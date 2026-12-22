#include "../runtime/access.hpp"
#include "agent_session.hpp"
#include "nodes.hpp"

#include <utility>

namespace dana::agents {

    node_task plain_node(agent_flags flags) {
        agent_session session(std::move(flags));
        if (!session.prepare()) {
            co_return;
        }
        toolset tools;
        tools.set_only({});
        session.configure(std::move(tools), access::all, {});
        if (session.print_prompt(true)) {
            co_return;
        }
        session.run_single_turn();
    }

} // namespace dana::agents
