#include "nodes.hpp"

#include "../runtime/access.hpp"
#include "../runtime/basic_context.hpp"
#include "../runtime/co_task.hpp"
#include "../runtime/errors.hpp"
#include "../runtime/facts.hpp"
#include "agent_flags.hpp"
#include "agent_session.hpp"
#include "tool_batch.hpp"
#include "turn_driver.hpp"

#include <array>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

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

        void append_recent_tool_blocks(std::string& recent, std::string_view blocks) {
            constexpr std::size_t kMaxRecentBytes = std::size_t{128} * 1024;
            if (!recent.empty() && !recent.ends_with('\n')) {
                recent += '\n';
            }
            recent.append(blocks);
            if (recent.size() > kMaxRecentBytes) {
                recent.erase(0, recent.size() - kMaxRecentBytes);
            }
        }

        loop_io make_loop_io(agent_session& session, tool_batch_state& runner, std::string& recent_tool_blocks) {
            loop_io io;
            io.turn = [&session](std::string_view prompt) {
                return session.turn(prompt);
            };
            io.after_turn = [&session] {
                session.after_turn();
            };
            io.tools_failed = [&runner] {
                return runner.last_failed();
            };
            io.tools_cancelled = [&runner] {
                return runner.last_cancelled();
            };
            io.run_tools =
              [&session, &runner, &recent_tool_blocks](std::string_view answer) -> std::optional<std::string> {
                auto batch = sync_wait(runner.run_text(answer));
                if (!batch) {
                    return std::nullopt;
                }
                append_recent_tool_blocks(recent_tool_blocks, batch->blocks);
                session.append_session_text(batch->blocks);
                return std::move(batch->blocks);
            };
            io.run_native_tools = [&session, &runner, &recent_tool_blocks](
                                    std::vector<ai::native_call> const& calls) -> std::optional<std::string> {
                auto batch = sync_wait(runner.run_native(calls, session.operations()));
                if (!batch) {
                    return std::nullopt;
                }
                append_recent_tool_blocks(recent_tool_blocks, batch->blocks);
                session.append_session_text(batch->blocks);
                return std::move(batch->blocks);
            };
            io.status = [&session](std::string_view text) {
                session.ui().status(text);
            };
            io.set_final_step = [&session](bool final) {
                session.set_final_step(final);
            };
            io.pending_background = [&session] {
                return session.pending_background();
            };
            return io;
        }

        void finish_agent_run(agent_session& session, loop_result const& result) {
            session.save();
            if (result.status != 0) {
                throw soft_error{"ai.agent: " + result.error + "\n",
                                 std::string(context.out()),
                                 context.no_clipboard(),
                                 context.input().piped()};
            }
            if (result.cancelled) {
                throw tool_error{130,
                                 "ai.agent: cancelled\n",
                                 std::string(context.out()),
                                 context.no_clipboard(),
                                 context.input().piped()};
            }
            if (result.exhausted) {
                session.ui().status("! stopped after " + std::to_string(result.turns) +
                                    " turns while the model was still calling tools\n");
            }

            std::string const out =
              session.aliases().reveal(session.flags().transcript ? result.transcript : result.answer);
            context.set_output(out);
            context.published().set(fact_keys::ai_provider, session.provider());
            context.published().set(fact_keys::agent, session.flags().agent);
            if (!session.aliases().empty()) {
                context.published().set(fact_keys::path_alias, alias::encode(session.aliases()));
            }
            if (!out.empty()) {
                context.published().set(fact_keys::ai_answer, out);
            }
        }

    } // namespace

    node_task plain_node() {
        auto flags = parse_agent_flags();
        // todo: why is this check necessary?
        if (flags.agent != "plain") {
            co_await invoke_agent_node(flags.agent);
            co_return;
        }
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

    node_task plan_node() {
        auto flags = parse_agent_flags();
        if (flags.agent != "plan") {
            co_await invoke_agent_node(flags.agent);
            co_return;
        }
        agent_session session(std::move(flags));
        if (!session.prepare()) {
            co_return;
        }
        session.configure(toolset{},
                          read_only_access(access::question | access::todo),
                          std::string{plan_instructions()});
        if (session.print_prompt(false)) {
            co_return;
        }
        session.start();
        resolved_permission resolved = session.resolve(permission_gate{});
        tool_batch_state    runner   = [&] {
            dynamic_scope scope{session.agent_view()};
            return tool_batch_state(
              session.aliases(),
              session.flags(),
              session.ui(),
              std::move(resolved),
              session.snapshot(),
              session.tools());
        }();
        std::string recent;
        loop_io     io     = make_loop_io(session, runner, recent);
        auto        result = co_await run_turn_driver(
          session.initial_prompt(),
          session.make_loop_options(),
          std::move(io),
          standard_policy(session.tools().can_edit()));
        finish_agent_run(session, result);
    }

    node_task build_node() {
        auto flags = parse_agent_flags();
        if (flags.agent != "build") {
            co_await invoke_agent_node(flags.agent);
            co_return;
        }
        agent_session session(std::move(flags));
        if (!session.prepare()) {
            co_return;
        }
        bool const native = session.provider_info().native_tools;
        session.configure(toolset{}, access::all, build_instructions(native));
        if (session.print_prompt(false)) {
            co_return;
        }
        session.start();
        resolved_permission resolved = session.resolve(permission_gate{});
        tool_batch_state    runner   = [&] {
            dynamic_scope scope{session.agent_view()};
            return tool_batch_state(
              session.aliases(),
              session.flags(),
              session.ui(),
              std::move(resolved),
              session.snapshot(),
              session.tools());
        }();
        std::string recent;
        loop_io     io     = make_loop_io(session, runner, recent);
        auto        result = co_await run_turn_driver(
          session.initial_prompt(),
          session.make_loop_options(),
          std::move(io),
          standard_policy(session.tools().can_edit()));
        finish_agent_run(session, result);
    }

    node_task explore_node() {
        auto flags = parse_agent_flags();
        if (flags.agent != "explore") {
            co_await invoke_agent_node(flags.agent);
            co_return;
        }
        agent_session session(std::move(flags));
        if (!session.prepare()) {
            co_return;
        }
        bool const native = session.provider_info().native_tools;
        session.configure(toolset{}, read_only_access(), std::string{explore_instructions(native)});
        if (session.print_prompt(false)) {
            co_return;
        }
        session.start();
        resolved_permission resolved = session.resolve(permission_gate{});
        tool_batch_state    runner   = [&] {
            dynamic_scope scope{session.agent_view()};
            return tool_batch_state(
              session.aliases(),
              session.flags(),
              session.ui(),
              std::move(resolved),
              session.snapshot(),
              session.tools());
        }();
        std::string recent;
        loop_io     io     = make_loop_io(session, runner, recent);
        auto        result = co_await run_turn_driver(
          session.initial_prompt(),
          session.make_loop_options(),
          std::move(io),
          standard_policy(session.tools().can_edit()));
        finish_agent_run(session, result);
    }

    node_task dispatch_agent_node() {
        auto flags = parse_agent_flags();
        co_await invoke_agent_node(flags.agent);
    }

    node_task invoke_agent_node(std::string_view const name) {
        auto const* const info = find_agent_node(name);
        if (info == nullptr) {
            throw usage_error{"ai.agent: unknown agent '" + std::string(name) + "'\n"};
        }
        co_await info->fn();
    }

    std::span<agent_node_info const> agent_nodes() noexcept {
        static constexpr std::array<agent_node_info, 4> kNodes{
          {
           {.name = "plain", .description = "One turn, no tools", .fn = &plain_node},
           {.name = "plan", .description = "Read-only planning agent", .fn = &plan_node},
           {.name = "build", .description = "Full coding agent with read/write tools", .fn = &build_node},
           {.name = "explore", .description = "Read-only search specialist", .fn = &explore_node},
           }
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
