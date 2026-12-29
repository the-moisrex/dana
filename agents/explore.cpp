#include "../core/strings.hpp"
#include "../runtime/access.hpp"
#include "../runtime/tool_call.hpp"
#include "agent_context.hpp"
#include "nodes.hpp"
#include "tool_batch.hpp"

#include <string>
#include <string_view>
#include <utility>

namespace dana::agents {

    namespace {

        std::string_view explore_instructions(bool const native) noexcept {
            if (native) {
                return "You are an exploration specialist. Search the workspace and report what you\n"
                       "find. You are read-only: never create, modify, delete, move or copy files, and\n"
                       "never run a mutating command. Prefer `glob` and `grep` and batch independent\n"
                       "searches in one response. Return absolute paths and concise findings, then\n"
                       "answer in plain prose with no tool call.\n";
            }
            return "You are an exploration specialist. Search the workspace and report what you\n"
                   "find. You are read-only: never create, modify, delete, move or copy files, and\n"
                   "never run a mutating command. Emit JSON tool calls for searches and return\n"
                   "absolute paths and concise findings in plain prose with no tool block.\n";
        }

    } // namespace

    node_task explore_node(agent_flags flags) {
        agent_context ctx(std::move(flags));
        if (!ctx.prepare()) {
            co_return;
        }
        ctx.set_tools(toolset{}, read_only_access());
        ctx.set_instructions(std::string{explore_instructions(ctx.native())});
        if (ctx.print_prompt(false)) {
            co_return;
        }
        ctx.start();

        loop_result result;
        std::string prompt = ctx.initial_prompt();
        std::string last_answer;
        int         refusals = 0;
        bool        acted    = false;

        for (int turn = 1; ctx.loop().max_turns == 0 || turn <= ctx.loop().max_turns; ++turn) {
            result.turns          = turn;
            bool const final_step = ctx.loop().max_turns != 0 && turn == ctx.loop().max_turns;
            ctx.set_final_step(final_step);

            std::string step_prompt = prompt;
            if (auto const background = agent_context::pending_background(); !background.empty()) {
                step_prompt += "\n\n";
                step_prompt += background;
            }
            if (final_step && !ctx.loop().max_steps_prompt.empty()) {
                step_prompt += ctx.loop().max_steps_prompt;
            }

            auto answered = co_await ctx.ai(step_prompt);
            if (answered.status != 0) {
                text::append_block(result.transcript, answered.answer);
                result.status = answered.status;
                result.answer = std::move(answered.answer);
                result.error  = answered.failure == ai::turn_failure::context_limit
                                  ? "the turn failed: context limit reached"
                                  : "the turn failed";
                ctx.finish(result);
                co_return;
            }
            ctx.after_turn();
            if (final_step) {
                text::append_block(result.transcript, answered.answer);
                result.answer    = std::move(answered.answer);
                result.exhausted = true;
                ctx.finish(result);
                co_return;
            }

            if (!answered.calls.empty()) {
                auto batch = co_await ctx.run_native_tools(answered.calls);
                if (!batch) {
                    text::append_block(result.transcript, answered.answer);
                    result.answer = std::move(answered.answer);
                    ctx.finish(result);
                    co_return;
                }
                acted         = true;
                result.answer = answered.answer;
                if (ctx.loop().show_tools) {
                    ctx.ui().status(batch->blocks);
                }
                text::append_block(result.transcript, answered.answer);
                text::append_block(result.transcript, batch->blocks);
                if (ctx.tools_cancelled()) {
                    result.cancelled = true;
                    ctx.finish(result);
                    co_return;
                }
                prompt.clear();
                continue;
            }

            auto batch = co_await ctx.run_tools(answered.answer);
            if (!batch) {
                no_tool_call_context const info{
                  .answer          = answered.answer,
                  .used_site_tools = answered.used_site_tools,
                  .acted           = acted,
                  .tools_failed    = ctx.tools_failed(),
                  .refusals        = refusals,
                  .last_answer     = last_answer,
                };
                auto const decision = ctx.no_tool_call(info);
                if (decision.action == no_tool_call_decision::kind::nudge) {
                    ++refusals;
                    ctx.ui().status("! no tool call; nudging the model\n");
                    last_answer = std::move(answered.answer);
                    prompt      = std::move(decision.prompt);
                    continue;
                }
                if (decision.action == no_tool_call_decision::kind::keep_previous) {
                    result.answer = std::move(last_answer);
                    ctx.finish(result);
                    co_return;
                }
                text::append_block(result.transcript, answered.answer);
                result.answer = std::move(answered.answer);
                ctx.finish(result);
                co_return;
            }

            acted         = true;
            result.answer = answered.answer;
            if (ctx.loop().show_tools) {
                ctx.ui().status(batch->blocks);
            }
            text::append_block(result.transcript, tool_call::replace_calls(answered.answer, batch->blocks));
            if (ctx.tools_cancelled()) {
                result.cancelled = true;
                ctx.finish(result);
                co_return;
            }
            prompt = ctx.tool_prompt(batch->blocks);
        }

        result.exhausted = ctx.loop().max_turns != 0;
        ctx.finish(result);
    }

} // namespace dana::agents
