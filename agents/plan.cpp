#include "agent.hpp"
#include "standard.hpp"

#include <string>
#include <utility>

namespace dana::agents {

    // NOLINTNEXTLINE(misc-use-internal-linkage)
    class plan_agent final : public agent {
      public:
        agent_info info() const override {
            return {.name = "plan", .description = "Read-only planning agent"};
        }

        toolset tools() const override {
            toolset value;
            value.exclude(find_tool("edit"));
            value.exclude(find_tool("write"));
            value.exclude(find_tool("run"));
            return value;
        }

        [[nodiscard]] bool read_only() const override {
            return true;
        }

        permission_gate permission() const override {
            permission_gate gate;
            // The read-only default denies shell; the predicate below already
            // rejects mutating commands, so widen shell back to allow for the
            // read-only inspection commands the plan agent is meant to run.
            gate.rules = {
              {             .action = "shell", .resource = "*", .verdict = permission::effect::allow},
              {.action = "external_directory", .resource = "*", .verdict = permission::effect::allow},
              {          .action = "subagent", .resource = "*",  .verdict = permission::effect::deny},
            };
            gate.predicate = [](tool_call::call const& call, std::string& reason) {
                if (call.name == "edit" || call.name == "write" || call.name == "run") {
                    reason = "the plan agent is read-only: '" + call.name + "' is not available\n";
                    return false;
                }
                if (call.name == "cli" && !permission::shell_input_is_read_only(call.input)) {
                    reason = "the plan agent only runs read-only commands\n";
                    return false;
                }
                return true;
            };
            return gate;
        }

        [[nodiscard]] std::string instructions(agent_context const&) const override {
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

        task<agent_result> run(agent_context& ctx) override {
            standard_options options;
            options.loop         = ctx.config().loop;
            options.instructions = instructions(ctx);
            return run_standard(ctx, std::move(options));
        }
    };

} // namespace dana::agents

// NOLINTNEXTLINE(bugprone-throwing-static-initialization, cert-err58-cpp, fuchsia-statically-constructed-objects)
DANA_AGENT("plan", "Read-only planning agent", ::dana::agents::plan_agent)
