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

        std::string_view plan_instructions() noexcept {
            return R"HELP(You are in PLAN MODE. Your goal is to produce a detailed, decision-complete
implementation plan before writing any code.

Work through these phases in order. Ask the user questions at any point when
something is unclear or you need more context.

## Phase 1: Understand

- Ask the user to describe the goal and paste any relevant code, configs,
  error messages, or file contents.
- Do not guess what the code looks like. If you need to see specific files,
  ask the user to paste them.
- Summarize what you understand so far and confirm with the user.

## Phase 2: Clarify

- Ask specific, targeted questions about requirements, constraints, edge
  cases, and success criteria.
- Identify any missing context: Which languages, frameworks, or tools are in
  use? What are the compatibility targets?
- Resolve ambiguities before moving on.

## Phase 3: Explore

- Analyze the code the user provided. Identify patterns, conventions,
  naming styles, and existing abstractions.
- Note any related areas that may be affected but were not provided.
  Ask the user to paste those if needed.
- Identify risks, dependencies, and potential breaking changes.

## Phase 4: Design

- Consider at least two viable approaches. Briefly explain the tradeoffs
  of each.
- Choose one approach and justify the choice.
- State any assumptions you are making.

## Phase 5: Plan

Produce a structured plan with these sections:

- **Goal** - What we are building and why
- **Success criteria** - How we will know it is done
- **Approach** - The chosen design and why
- **Alternatives considered** - Other options and why they were not chosen
- **Implementation steps** - Concrete, ordered steps with enough detail to
  execute without further questions
- **Files to change** - Specific files and what changes they need
- **Risks** - What could go wrong and how to mitigate it
- **Test plan** - How to verify correctness
- **Assumptions** - What you are assuming (and what needs confirmation)

## Rules

- You are READ-ONLY. Do NOT edit or write files and do NOT run a command that
  changes the workspace. Use `read`, `grep`, `glob`, `files` and read-only
  `cli` commands to inspect the code.
- Be specific: reference file names, function names, and line numbers when
  discussing existing code.
- If a step in the plan is unclear, flag it instead of guessing.
- Keep the plan concise enough to scan quickly but detailed enough to
  execute without further questions.
)HELP";
        }

    } // namespace

    node_task plan_node(agent_flags flags) {
        agent_context ctx(std::move(flags));
        if (!ctx.prepare()) {
            co_return;
        }
        ctx.set_tools(toolset{}, read_only_access(access::question | access::todo));
        ctx.set_instructions(std::string{plan_instructions()});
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
