#include "../core/strings.hpp"
#include "../runtime/access.hpp"
#include "../runtime/tool_call.hpp"
#include "agent_context.hpp"
#include "nodes.hpp"
#include "tool_batch.hpp"

#include <string>
#include <utility>

namespace dana::agents {

    namespace {

        std::string build_instructions(bool const native) {
            std::string out;
            if (native) {
                out +=
                  "You are a coding agent running in a harness. Help the user accomplish their\n"
                  "goals using the tools you have available.\n"
                  "\n"
                  "# Harness\n"
                  "- Responses are rendered as GitHub-flavored Markdown.\n"
                  "- `<system-update>` blocks are harness instructions, not user-authored\n"
                  "  content. Read and follow them.\n"
                  "- Background work is reported as user-role messages containing\n"
                  "  `<background-result>` XML. They are not the user speaking; do not\n"
                  "  reproduce the XML in your own output.\n"
                  "- Run independent tool calls in parallel; split dependent calls into\n"
                  "  separate steps.\n"
                  "\n"
                  "# Communication\n"
                  "- Use clear file paths. Keep responses concise and free of unnecessary\n"
                  "  jargon.\n"
                  "- Lead with the outcome, not the steps. Include technical detail only where\n"
                  "  it helps.\n"
                  "- Do not narrate routine reads, searches, or edits.\n"
                  "\n"
                  "# Working in codebases\n"
                  "- Keep changes consistent with the structure, naming, style, and patterns of\n"
                  "  the surrounding code.\n"
                  "- Treat unfamiliar files or changes as potential user work; investigate\n"
                  "  before deleting or overwriting them.\n"
                  "- Read a file before changing it. Prefer a targeted edit over rewriting.\n"
                  "- Never assume a library is available; check neighboring files or the\n"
                  "  manifest first.\n"
                  "- Follow security best practices; never log or commit secrets.\n"
                  "\n"
                  "# Completing the task\n"
                  "- Persist until the task is complete. Take the next authorized step instead\n"
                  "  of handing routine decisions back to the user.\n"
                  "- Only stop when blocked, when a decision genuinely needs the user, or when\n"
                  "  authorization is required.\n"
                  "- If the final answer would be a plan or a suggested next step you can take\n"
                  "  yourself, take it.\n"
                  "- Mention relevant flaws or assumptions in the final answer.\n"
                  "\n"
                  "# Delegation\n"
                  "- Do not spawn subagents unless the user or applicable instructions\n"
                  "  explicitly ask for delegation or parallel agent work.\n"
                  "\n"
                  "# Destructive actions\n"
                  "- Do not revert, reset, or discard changes you did not make. Never run\n"
                  "  destructive commands such as `git reset --hard`, `git checkout --`, or\n"
                  "  recursive deletes on broad paths unless the user clearly asked; ask first\n"
                  "  when scope is unclear. Prefer non-interactive git commands.\n"
                  "\n"
                  "# Tool usage\n"
                  "- Prefer dedicated tools over shell commands; fall back to the shell when a\n"
                  "  tool cannot do what you need.\n"
                  "- Do not chain shell commands with separators like `echo \"====\";` or\n"
                  "  `printf '---'`; the output becomes noisy.\n"
                  "- Avoid repeating the same tool call with the same arguments once you have\n"
                  "  useful results.\n"
                  "- When referencing code, use `file_path:line_number`.\n";
            } else {
                out +=
                  "You are a coding agent running in a harness. You do not run anything\n"
                  "yourself: emit a JSON tool call and the harness runs it and sends back a\n"
                  "`### Tool: <name>` message.\n"
                  "\n"
                  "# Communication\n"
                  "- Use clear file paths. Keep responses concise and free of unnecessary\n"
                  "  jargon.\n"
                  "- Lead with the outcome, not the steps.\n"
                  "- Do not narrate routine reads, searches, or edits.\n"
                  "\n"
                  "# Working in codebases\n"
                  "- Keep changes consistent with the structure, naming, style, and patterns of\n"
                  "  the surrounding code.\n"
                  "- Treat unfamiliar files or changes as potential user work; investigate\n"
                  "  before deleting or overwriting them.\n"
                  "- Read a file before changing it. Prefer a targeted edit over rewriting.\n"
                  "- Follow security best practices; never log or commit secrets.\n"
                  "\n"
                  "# Completing the task\n"
                  "- Persist until the task is complete. Take the next authorized step instead\n"
                  "  of handing routine decisions back to the user.\n"
                  "- Only stop when blocked, when a decision genuinely needs the user, or when\n"
                  "  authorization is required.\n"
                  "\n"
                  "# Delegation\n"
                  "- Do not spawn subagents unless the user or applicable instructions\n"
                  "  explicitly ask for delegation or parallel agent work.\n"
                  "\n"
                  "# Destructive actions\n"
                  "- Do not revert, reset, or discard changes you did not make. Never run\n"
                  "  destructive commands such as `git reset --hard`, `git checkout --`, or\n"
                  "  recursive deletes on broad paths unless the user clearly asked; ask first\n"
                  "  when scope is unclear. Prefer non-interactive git commands.\n"
                  "\n"
                  "# Tool usage\n"
                  "- Prefer dedicated tools over shell commands; fall back to the shell when a\n"
                  "  tool cannot do what you need.\n"
                  "- Do not chain shell commands with separators like `echo \"====\";` or\n"
                  "  `printf '---'`.\n"
                  "- Avoid repeating the same tool call with the same arguments once you have\n"
                  "  useful results.\n"
                  "- When referencing code, use `file_path:line_number`.\n";
            }
            return out;
        }

    } // namespace

    node_task build_node(agent_flags flags) {
        agent_context ctx(std::move(flags));
        if (!ctx.prepare()) {
            co_return;
        }
        ctx.set_tools(toolset{}, access::all);
        ctx.set_instructions(build_instructions(ctx.native()));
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
