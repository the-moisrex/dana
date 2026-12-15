#include "read_only.hpp"

#include "../runtime/permission.hpp"

#include <string>

namespace dana::agents {

    toolset read_only_toolset(bool const search_only) {
        toolset value;
        value.exclude(find_tool("edit"));
        value.exclude(find_tool("write"));
        value.exclude(find_tool("patch"));
        value.exclude(find_tool("nolint"));
        value.exclude(find_tool("run"));
        if (search_only) {
            value.exclude(find_tool("question"));
            value.exclude(find_tool("subagent"));
            value.exclude(find_tool("todowrite"));
        }
        return value;
    }

    permission_gate read_only_gate(std::string_view const agent_name) {
        permission_gate gate;
        // The read-only default denies shell; the predicate below already
        // rejects mutating commands, so widen shell back to allow for the
        // read-only inspection commands these agents are meant to run.
        gate.rules = {
          {             .action = "shell", .resource = "*", .verdict = permission::effect::allow},
          {.action = "external_directory", .resource = "*", .verdict = permission::effect::allow},
          {          .action = "subagent", .resource = "*",  .verdict = permission::effect::deny},
        };
        gate.predicate = [name = std::string(agent_name)](tool_call::call const& call, std::string& reason) {
            if (call.name == "edit" || call.name == "write" || call.name == "patch" || call.name == "nolint" ||
                call.name == "run")
            {
                reason = "the " + name + " agent is read-only: '" + call.name + "' is not available\n";
                return false;
            }
            if (call.name == "cli" && !permission::shell_input_is_read_only(call.input)) {
                reason = "the " + name + " agent only runs read-only commands\n";
                return false;
            }
            return true;
        };
        return gate;
    }

} // namespace dana::agents
