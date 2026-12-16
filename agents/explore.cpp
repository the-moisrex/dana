#include "../runtime/access.hpp"
#include "agent.hpp"
#include "loop.hpp"
#include "request.hpp"

#include <string>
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

        // The explore subagent: a search specialist that never mutates the
        // workspace. It can read, grep, glob, fetch and run read-only commands, and
        // returns absolute paths and concise findings.
        struct explore_agent final : agent {
            agent_info info() const override {
                return {.name = "explore", .description = "Read-only search specialist"};
            }

            task<agent_result> run(agent_request& request) override {
                bool const native = request.provider != nullptr && request.provider->native_tools;
                loop_spec  spec;
                spec.granted      = read_only_access();
                spec.instructions = explore_instructions(native);
                co_return run_agent_loop(request, std::move(spec));
            }
        };

    } // namespace

} // namespace dana::agents

DANA_AGENT("explore", "Read-only search specialist", ::dana::agents::explore_agent)
