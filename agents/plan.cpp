#include "agent.hpp"
#include "standard.hpp"

#include <algorithm>
#include <array>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace dana::agents {

    namespace {

        std::string_view basename(std::string_view program) {
            auto const slash = program.find_last_of('/');
            return slash == std::string_view::npos ? program : program.substr(slash + 1);
        }

        std::vector<std::string> command_words(nlohmann::json const& input) {
            std::vector<std::string> words;
            auto const               entry = input.find("command");
            if (entry == input.end()) {
                return words;
            }
            if (entry->is_string()) {
                // The `cli` tool receives one shell string, so split it into
                // words before looking at the program and its arguments.
                std::istringstream stream{entry->get_ref<std::string const&>()};
                std::string        word;
                while (stream >> word) {
                    words.push_back(std::move(word));
                }
            } else if (entry->is_array()) {
                for (auto const& value : *entry) {
                    if (value.is_string()) {
                        words.push_back(value.get<std::string>());
                    }
                }
            }
            return words;
        }

        bool contains_word(std::vector<std::string> const& words, std::string_view wanted) {
            return std::ranges::any_of(words, [&](std::string const& word) {
                return word == wanted;
            });
        }

        // A conservative read-only check for the `cli` tool. Policy still runs
        // afterwards; this only keeps the plan agent from asking for an edit.
        bool read_only_command(nlohmann::json const& input) {
            auto const words = command_words(input);
            if (words.empty()) {
                return true;
            }
            std::string_view const                            program = basename(words.front());
            static constexpr std::array<std::string_view, 12> writers = {
              "rm",
              "rmdir",
              "mv",
              "cp",
              "mkdir",
              "touch",
              "tee",
              "dd",
              "truncate",
              "chmod",
              "chown",
              "patch",
            };
            if (std::ranges::find(writers, program) != writers.end()) {
                return false;
            }
            if (program == "sed" && contains_word(words, "-i")) {
                return false;
            }
            if (program == "git") {
                static constexpr std::array<std::string_view, 9> readers = {
                  "status",
                  "diff",
                  "log",
                  "show",
                  "rev-parse",
                  "ls-files",
                  "grep",
                  "blame",
                  "branch",
                };
                if (words.size() < 2) {
                    return true;
                }
                return std::ranges::find(readers, std::string_view{words.at(1)}) != readers.end();
            }
            return true;
        }

    } // namespace

    // NOLINTNEXTLINE(misc-use-internal-linkage)
    class plan_agent final : public agent {
      public:
        agent_info info() const override {
            return {.name = "plan", .description = "Read-only planning agent", .subagent = false};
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
                if (call.name == "cli" && !read_only_command(call.input)) {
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
