#include "invoke.hpp"

#include "./basic_context.hpp"
#include "hook_registry.hpp"
#include "tool_descriptor.hpp"

#include <string>
#include <utility>

namespace dana {

    void invoke_tool(tool_descriptor const& desc, basic_context& ctx) {
        dynamic_scope const scope{ctx};
        ctx.check_cancelled();
        run_tool_pre();
        try {
            node_task task = desc.step_fn();
            while (!task.done()) {
                task.resume();
                if (auto event = task.take_yielded()) {
                    ctx.emit(*event);
                } else if (auto component = task.take_yielded_component()) {
                    ctx.emit_component(*component);
                }
            }
            // Rethrow any exception captured by the coroutine frame.
            task.await_resume();
        } catch (...) {
            run_tool_post();
            throw;
        }
        run_tool_post();
        ctx.check_cancelled();
    }

} // namespace dana
