#include "agent.hpp"
#include "loop.hpp"
#include "read_only.hpp"
#include "request.hpp"

#include <string>
#include <utility>

namespace dana::agents {

    namespace {

        std::string explore_instructions(bool const native) {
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

    // The explore subagent: a search specialist that never mutates the
    // workspace. It can read, grep, glob, fetch and run read-only commands, and
    // returns absolute paths and concise findings.
    // NOLINTNEXTLINE(misc-use-internal-linkage)
    class explore_agent final : public agent {
      public:
        agent_info info() const override {
            return {.name = "explore", .description = "Read-only search specialist"};
        }

        // NOLINTNEXTLINE(cppcoreguidelines-avoid-reference-coroutine-parameters)
        task<agent_result> run(agent_request& request) override {
            bool const native = request.provider != nullptr && request.provider->native_tools;
            loop_spec  spec;
            spec.tools        = read_only_toolset(true);
            spec.granted      = read_only_access(true);
            spec.instructions = explore_instructions(native);
            spec.permission   = read_only_gate("explore");
            spec.read_only    = true;
            co_return run_agent_loop(request, std::move(spec));
        }
    };

} // namespace dana::agents

// NOLINTNEXTLINE(bugprone-throwing-static-initialization, cert-err58-cpp, fuchsia-statically-constructed-objects)
DANA_AGENT("explore", "Read-only search specialist", ::dana::agents::explore_agent)
