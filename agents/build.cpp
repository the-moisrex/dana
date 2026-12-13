#include "agent.hpp"
#include "standard.hpp"

#include <string>
#include <utility>

namespace dana::agents {

    // NOLINTNEXTLINE(misc-use-internal-linkage)
    class build_agent final : public agent {
      public:
        agent_info info() const override {
            return {.name = "build", .description = "Full coding agent with read/write tools"};
        }

        [[nodiscard]] std::string instructions(agent_context const& ctx) const override {
            toolset const& tools = ctx.tools_visible();
            bool const     edit  = tools.can_edit();
            std::string    out;
            if (ctx.native()) {
                out +=
                  "You are a coding agent working in the user's workspace. Use the provided\n"
                  "tools to read, search, edit and run commands; the harness executes every\n"
                  "call and returns its result. Act instead of describing: when the task asks\n"
                  "for a change, make it with the tools and then report what changed. Keep\n"
                  "answers concise. When the work is complete, answer in plain prose with no\n"
                  "tool call.\n";
            } else {
                out +=
                  "You are a coding agent working in the user's workspace. You do not run\n"
                  "anything yourself: emit a JSON tool call and the harness runs it and\n"
                  "sends back a `### Tool: <name>` message. Act instead of describing: when\n"
                  "the task asks for a change, emit the call and then report what changed.\n"
                  "When the work is complete, answer in plain prose with no tool block.\n";
            }
            if (edit) {
                out +=
                  "You may modify files. Read a file before changing it, prefer a targeted\n"
                  "edit over rewriting, and verify your change when a check is available.\n";
            } else {
                out +=
                  "You are read-only in this session: do not attempt to edit, write or run\n"
                  "mutating commands. Explain the issue and propose the exact change instead.\n";
            }
            if (tools.visible("question")) {
                out +=
                  "Ask a clarifying question only when a decision genuinely needs the user;\n"
                  "otherwise make a reasonable assumption and continue.\n";
            }
            if (tools.visible("todowrite")) {
                out += "For a multi-step task, keep a short todo list and update it as you go.\n";
            }
            return out;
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
DANA_AGENT("build", "Full coding agent with read/write tools", ::dana::agents::build_agent)
