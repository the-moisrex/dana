#include "invoke.hpp"

#include "hook_registry.hpp"
#include "tool_registry.hpp"

#include <string>
#include <utility>

namespace dana {

    void invoke_tool(tool_descriptor const& desc, basic_context& ctx) {
        ctx.check_cancelled();
        run_tool_pre(ctx);
        try {
            if (desc.step_fn == nullptr) {
                throw tool_error{3, "prompt: tool '" + std::string(desc.name) + "' has no executor\n"};
            }
            node_task task = desc.step_fn(ctx);
            while (!task.done()) {
                task.resume();
                if (auto event = task.take_yielded()) {
                    ctx.emit(*event);
                }
            }
            // Rethrow any exception captured by the coroutine frame.
            task.await_resume();
        } catch (...) {
            run_tool_post(ctx);
            throw;
        }
        run_tool_post(ctx);
        ctx.check_cancelled();
    }

} // namespace dana
