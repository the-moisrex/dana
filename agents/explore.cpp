#include "../runtime/access.hpp"
#include "agent_runner.hpp"
#include "agent_session.hpp"
#include "nodes.hpp"

#include <string>
#include <string_view>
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

    } // namespace

    node_task explore_node(agent_flags flags) {
        agent_session session(std::move(flags));
        if (!session.prepare()) {
            co_return;
        }
        bool const native = session.provider_info().native_tools;
        session.configure(toolset{}, read_only_access(), std::string{explore_instructions(native)});
        if (session.print_prompt(false)) {
            co_return;
        }
        co_await run_agent_loop(session);
    }

} // namespace dana::agents
