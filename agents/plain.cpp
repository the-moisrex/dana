#include "../runtime/access.hpp"
#include "agent_context.hpp"
#include "agent_flags.hpp"
#include "nodes.hpp"

namespace dana::agents {

    node_task plain_node() {
        agent_context ctx(parse_agent_flags());
        if (!ctx.prepare()) {
            co_return;
        }
        ctx.set_tools(toolset{}, access::all);
        ctx.set_instructions({});
        if (ctx.print_prompt(true)) {
            co_return;
        }
        ctx.run_single_turn();
    }

} // namespace dana::agents
