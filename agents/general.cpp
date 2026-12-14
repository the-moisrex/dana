#include "agent.hpp"
#include "standard.hpp"

#include <string>
#include <utility>

namespace dana::agents {

    // The general-purpose subagent: the full build toolset minus the tools that
    // would recurse or interrupt the parent (`question`, `subagent`). It is
    // selectable directly and is the default target for a subagent call.
    // NOLINTNEXTLINE(misc-use-internal-linkage)
    class general_agent final : public agent {
      public:
        agent_info info() const override {
            return {.name = "general", .description = "General-purpose subagent"};
        }

        toolset tools() const override {
            toolset value;
            value.exclude(find_tool("question"));
            value.exclude(find_tool("subagent"));
            return value;
        }

        [[nodiscard]] std::string instructions(agent_context const& ctx) const override {
            // todo: these instructions don't add much value for the AI; useless?
            if (ctx.native()) {
                return "You are a general-purpose coding subagent. Inspect the workspace with the\n"
                       "provided tools, make the requested change, and report the result. Run each\n"
                       "tool call through the harness; never claim a tool is unavailable. Work until\n"
                       "the task is complete, then answer in plain prose with no tool call.\n";
            }

            // todo: are we general purpose or coding sub-agent? What is this?
            return "You are a general-purpose coding subagent. You do not run anything yourself;\n"
                   "emit a JSON tool call and the harness runs it in the workspace. Work until the\n"
                   "task is complete, then answer in plain prose with no tool block.\n";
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
DANA_AGENT("general", "General-purpose subagent", ::dana::agents::general_agent)
