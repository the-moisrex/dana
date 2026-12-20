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
            if (desc.step_fn != nullptr) {
                node_task task = desc.step_fn(ctx);
                while (!task.done()) {
                    task.resume();
                    if (auto event = task.take_yielded()) {
                        ctx.emit(*event);
                    }
                }
                // Rethrow any exception captured by the coroutine frame.
                task.await_resume();
            } else if (desc.execute_fn != nullptr) {
                // Legacy tools see the presentation-stripped args through a
                // temporary view and write into a temporary result that is folded
                // back into the context after the call.
                view legacy_view{
                  .name     = ctx.name(),
                  .args     = ctx.args(),
                  .text     = ctx.text(),
                  .index    = ctx.index(),
                  .body     = ctx.body(),
                  .prior_   = &ctx.prior(),
                  .env_     = &ctx.env(),
                  .in_      = &ctx.input(),
                  .chain    = ctx.chain(),
                  .head     = ctx.head_lines(),
                  .granted  = ctx.granted(),
                  .api_mode = ctx.api_mode(),
                };
                result legacy_result;
                legacy_result.stream = ctx.stream();
                legacy_result.output_filter = [&ctx](std::uint8_t const stream, std::string& chunk) {
                    ctx.apply_output_filter(stream == 0 ? output_stream::out : output_stream::err, chunk);
                };
                try {
                    desc.execute_fn(legacy_view, legacy_result);
                } catch (...) {
                    legacy_result.output_filter = nullptr;
                    ctx.adopt_result(std::move(legacy_result));
                    throw;
                }
                legacy_result.output_filter = nullptr;
                if (ctx.head_lines() && !legacy_result.stdout_streamed) {
                    std::size_t const limit = *ctx.head_lines();
                    std::size_t       start = 0;
                    std::size_t       lines = 0;
                    while (start < legacy_result.out.size() && lines < limit) {
                        auto const newline = legacy_result.out.find('\n', start);
                        if (newline == std::string::npos) {
                            start = legacy_result.out.size();
                            break;
                        }
                        start = newline + 1;
                        ++lines;
                    }
                    legacy_result.out.resize(start);
                }
                ctx.adopt_result(std::move(legacy_result));
            } else {
                throw tool_error{3, "prompt: tool '" + std::string(desc.name) + "' has no executor\n"};
            }
        } catch (...) {
            run_tool_post(ctx);
            throw;
        }
        run_tool_post(ctx);
        ctx.check_cancelled();
    }

    void invoke_tool(tool_descriptor const& desc, view const& input, result& output, invocation_options options) {
        basic_context ctx(input, options);
        ctx.set_stream(output.stream);
        invoke_tool(desc, ctx);
        output = ctx.release_result();
    }

} // namespace dana
