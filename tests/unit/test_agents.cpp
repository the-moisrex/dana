// The agent registry and the controller contract: registration, lookup,
// catalog visibility, the execution boundary, and the coroutine task type.
// The plan/build/explore agents register themselves through `DANA_AGENT`, so
// linking the library is enough to populate the registry.

#include "../../agents/agent.hpp"
#include "../../agents/read_only.hpp"
#include "../../agents/task.hpp"

#include <iostream>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace {

    int failures = 0;

    void check(bool condition, std::string_view what) {
        if (!condition) {
            std::cerr << "FAIL: " << what << '\n';
            ++failures;
        }
    }

    void check_equal(std::string_view actual, std::string_view expected, std::string_view what) {
        if (actual != expected) {
            std::cerr << "FAIL: " << what << "\n  expected: " << expected << "\n  actual:   " << actual << '\n';
            ++failures;
        }
    }

    dana::tool_call::call make_call(std::string name, nlohmann::json input = {}) {
        dana::tool_call::call call;
        call.name  = std::move(name);
        call.input = std::move(input);
        return call;
    }

    dana::agents::task<int> answer_task(int value) {
        co_return value + 1;
    }

    dana::agents::task<std::string> echo_task(std::string value) {
        co_return value;
    }

} // namespace

int main() {
    using namespace dana::agents;

    // The built-in agents are registered.
    auto const agents = list_agents();
    check(!agents.empty(), "at least one agent is registered");

    auto const* plan_info = find_agent_info("plan");
    check(plan_info != nullptr, "plan is registered");
    auto const* build_info = find_agent_info("build");
    check(build_info != nullptr, "build is registered");
    if (plan_info != nullptr && build_info != nullptr) {
        check(plan_info->name != build_info->name, "plan and build are distinct agents");
        check(!plan_info->description.empty(), "plan has a description");
    }

    check(find_agent_info("does-not-exist") == nullptr, "unknown agent is not found");

    auto plan = create_agent("plan");
    check(plan != nullptr, "plan can be created");
    auto build = create_agent("build");
    check(build != nullptr, "build can be created");
    check(create_agent("does-not-exist") == nullptr, "creating an unknown agent returns null");

    {
        auto const plan_access = read_only_access(false);
        check(dana::covers(plan_access,
                           dana::access::read | dana::access::executable | dana::access::question | dana::access::lsp),
              "plan access grants read, execution, question and lsp");
        check(!dana::has(plan_access, dana::access::write), "plan access has no write bits");
        check(!dana::has(plan_access, dana::access::subagent), "plan access has no subagent bit");
        check(!dana::has(plan_access, dana::access::network), "plan access has no network bits");
        check(!dana::has(plan_access, dana::access::clipboard), "plan access has no clipboard bits");
        check(!dana::has(plan_access, dana::access::mcp), "plan access has no mcp bit");

        auto const tools = read_only_toolset(false);
        check(!tools.visible(find_tool("edit")), "plan hides edit");
        check(!tools.visible(find_tool("write")), "plan hides write");
        check(!tools.visible(find_tool("run")), "plan hides run");
        check(!tools.visible(find_tool("subagent")), "plan hides subagent");
        check(tools.visible(find_tool("read")), "plan sees read");
        check(tools.visible(find_tool("grep")), "plan sees grep");
        check(tools.visible(find_tool("question")), "plan sees question");
        check(!tools.can_edit(), "plan is not editable");

        auto const  gate = read_only_gate("plan");
        std::string reason;
        check(!dana::agents::allow(gate, make_call("edit"), reason), "plan denies edit");
        check(!dana::agents::allow(gate,
                                   make_call("cli",
                                             {
                                               {"command", "rm -rf build"}
        }),
                                   reason),
              "plan denies a write command");
        check(dana::agents::allow(gate,
                                  make_call("cli",
                                            {
                                              {"command", "git status"}
        }),
                                  reason),
              "plan allows a read command");
        check(!dana::agents::allow(gate,
                                   make_call("cli",
                                             {
                                               {"command", "sed -i s/a/b/ f"}
        }),
                                   reason),
              "plan denies sed -i");
    }

    {
        auto const explore_access = read_only_access(true);
        check(dana::covers(explore_access, dana::access::read | dana::access::executable | dana::access::lsp),
              "explore access grants read, execution and lsp");
        check(!dana::has(explore_access, dana::access::question), "explore access has no question bit");
        check(!dana::has(explore_access, dana::access::subagent), "explore access has no subagent bit");
        check(!dana::has(explore_access, dana::access::write), "explore access has no write bits");

        auto const tools = read_only_toolset(true);
        check(!tools.visible(find_tool("edit")), "explore hides edit");
        check(!tools.visible(find_tool("question")), "explore hides question");
        check(!tools.visible(find_tool("subagent")), "explore hides subagent");
        check(!tools.visible(find_tool("todowrite")), "explore hides todowrite");
        check(tools.visible(find_tool("read")), "explore sees read");
        check(!tools.can_edit(), "explore is not editable");
    }

    if (build != nullptr) {
        toolset all;
        check(all.visible(find_tool("edit")), "build sees edit");
        check(all.visible(find_tool("write")), "build sees write");
        check(all.visible(find_tool("cli")), "build sees cli");
        check(all.can_edit(), "build is editable");
        check(find_tool("edit").edits_files(), "edit declares edits_files");
        check(!find_tool("does-not-exist"), "unknown tool ref is empty");

        dana::agents::toolset empty_whitelist;
        empty_whitelist.set_only({});
        check(!empty_whitelist.visible(find_tool("read")), "an empty whitelist hides every tool");
        check(!empty_whitelist.can_edit(), "an empty whitelist cannot edit");

        dana::agents::toolset restricted;
        restricted.set_access(dana::access::read);
        check(restricted.visible(find_tool("read")), "access: read visible with read grant");
        check(!restricted.visible(find_tool("edit")), "access: edit hidden with read grant");
        check(!restricted.visible(find_tool("cli")), "access: cli hidden with read grant");
        restricted.set_access(dana::access::read | dana::access::executable);
        check(restricted.visible(find_tool("cli")), "access: cli visible with executable grant");
        check(!restricted.visible(find_tool("edit")), "access: executable does not grant write");
        check(find_tool("read").required() == dana::access::read, "access: tool ref exposes required mask");
        std::string     reason;
        permission_gate gate;
        check(dana::agents::allow(gate, make_call("edit"), reason), "an empty gate allows edit");
    }

    // Coroutines: a lazy task is driven to completion by `sync_wait`.
    check(sync_wait(answer_task(41)) == 42, "task<int> returns its value");
    check_equal(sync_wait(echo_task("hello")), "hello", "task<string> returns its value");

    if (failures != 0) {
        std::cerr << failures << " agent test(s) failed\n";
        return 1;
    }
    std::cout << "agent tests passed\n";
    return 0;
}
