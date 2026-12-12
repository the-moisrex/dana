#include "agent.hpp"
#include "standard.hpp"

#include <string>
#include <utility>

namespace dana::agents {

    // NOLINTNEXTLINE(misc-use-internal-linkage)
    class build_agent final : public agent {
      public:
        agent_info info() const override {
            return {.name = "build", .description = "Full coding agent with read/write tools", .color = "#7aa2f7"};
        }

        [[nodiscard]] std::string instructions(agent_context const& ctx) const override {
            if (ctx.native()) {
                return "You are the planner of a coding agent. Call the provided tools to inspect\n"
                       "and change the user's workspace. The harness runs each call and returns its\n"
                       "output as a tool result. Never say a tool is unavailable or that you cannot\n"
                       "access the workspace: just call it. Work until the task is complete, then\n"
                       "answer in plain prose with no tool call. Your first response must be a tool\n"
                       "call (not prose, not a refusal, not a report) unless the task is purely\n"
                       "conversational.\n";
            }
            return "You are the planner of a coding agent. You do NOT run anything yourself and\n"
                   "you have no terminal of your own. Instead you emit a JSON tool call; an\n"
                   "external harness runs it in the user's workspace and sends you the output as a\n"
                   "`### Tool: <name>` message. So never say a tool is unavailable or that you\n"
                   "cannot access the workspace: just emit the call and the harness will run it.\n"
                   "Work until the task is complete, then answer in plain prose with NO tool block.\n"
                   "Your first response must be a tool call (not prose, not a refusal, not a\n"
                   "report) unless the task is purely conversational.\n";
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
DANA_AGENT("build", "Full coding agent with read/write tools", "#7aa2f7", ::dana::agents::build_agent)
