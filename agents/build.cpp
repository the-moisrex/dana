#include "../ai/agent_loop.hpp"
#include "agent.hpp"

#include <string>

namespace dana::agents {

    // NOLINTNEXTLINE(misc-use-internal-linkage)
    class build_agent final : public loop_agent {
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

        void configure(ai::agent_loop_options& loop) const override {
            loop.tool_result_prefix =
              "Continue the task: emit the next tool call, or answer without one when done.\n"
              "Do not repeat a call whose result is already shown.\n\n";
            loop.refusal_retries = 3;
            loop.refusal_nudge =
              "STOP. Do not use any built-in or site-side Python sandbox, `code-run`,\n"
              "`canvas`, file upload, or other built-in tool. They run on a different\n"
              "machine and cannot see this workspace; using them is the bug. You are the\n"
              "planner of an external coding harness. The file content in the previous\n"
              "message is only a reference snapshot; the real file is on disk and the\n"
              "harness will run your call against it. Emit exactly one fenced ```json\n"
              "tool call now, using the tools from the first message, for example\n"
              "```json\n"
              "{\"tool\": \"edit\", \"input\": {\"path\": \"path/to/file\", \"old\": \"exact text\", \"new\": "
              "\"replacement\"}}\n"
              "```\n"
              "Do not explain, do not paste a patch, and do not reply DONE until a tool has\n"
              "actually run. If the task is already complete, reply with exactly: DONE\n";
            loop.nudge_on_no_action = true;
            loop.completion_marker  = "DONE";
        }
    };

} // namespace dana::agents

// NOLINTNEXTLINE(bugprone-throwing-static-initialization, cert-err58-cpp, fuchsia-statically-constructed-objects)
DANA_AGENT("build", "Full coding agent with read/write tools", "#7aa2f7", ::dana::agents::build_agent)
