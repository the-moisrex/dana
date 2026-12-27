// The agent registry and the controller contract: registration, lookup,
// catalog visibility, the execution boundary, and the coroutine task type.
// The plan/build/explore agents register themselves through `DANA_AGENT`, so
// linking the library is enough to populate the registry.

#include "../../agents/naming.hpp"
#include "../../agents/nodes.hpp"
#include "../../agents/permission.hpp"
#include "../../agents/toolset.hpp"
#include "../../runtime/co_task.hpp"

#include <iostream>
#include <memory>
#include <nlohmann/json.hpp>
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

    dana::co_task<int> answer_task(int value) {
        co_return value + 1;
    }

    dana::co_task<std::string> echo_task(std::string value) {
        co_return value;
    }

} // namespace

int main() {
    using dana::agents::agent_nodes;
    using dana::agents::allow;
    using dana::agents::find_agent_node;
    using dana::agents::find_tool;
    using dana::agents::is_agent_prompt_name;
    using dana::agents::parse_agent_prompt;
    using dana::agents::permission_gate;
    using dana::agents::toolset;

    // The built-in agents are registered in the node table.
    auto const agents = agent_nodes();
    check(!agents.empty(), "at least one agent is registered");

    auto const* plan_info = find_agent_node("plan");
    check(plan_info != nullptr, "plan is registered");
    auto const* build_info = find_agent_node("build");
    check(build_info != nullptr, "build is registered");
    if (plan_info != nullptr && build_info != nullptr) {
        check(plan_info->name != build_info->name, "plan and build are distinct agents");
        check(!plan_info->description.empty(), "plan has a description");
    }

    check(find_agent_node("does-not-exist") == nullptr, "unknown agent is not found");

    {
        auto const bare = parse_agent_prompt("ai.gap");
        check_equal(bare.provider, "gap", "a bare provider name keeps its provider");
        check(bare.agent.empty(), "a bare provider name leaves the agent omitted");
        check(!bare.agent_explicit, "a bare provider name does not select an agent");

        auto const explicit_agent = parse_agent_prompt("ai.gap.plan");
        check_equal(explicit_agent.provider, "gap", "an explicit agent name keeps its provider");
        check_equal(explicit_agent.agent, "plan", "an explicit agent name carries the agent");
        check(explicit_agent.agent_explicit, "an explicit agent name selects an agent");

        auto const providerless = parse_agent_prompt("ai.plan");
        check(providerless.provider.empty(), "a providerless agent name has no provider");
        check_equal(providerless.agent, "plan", "a providerless agent name carries the agent");
        check(providerless.agent_explicit, "a providerless agent name selects an agent");

        check(is_agent_prompt_name("ai.gap"), "a bare ai provider is an agent prompt");
        check(is_agent_prompt_name("chat.gap.plan"), "a chat agent prompt is an agent prompt");
        check(!is_agent_prompt_name("note"), "a non-ai prompt is not an agent prompt");
        check(!is_agent_prompt_name("ai."), "an empty ai suffix is not an agent prompt");
    }

    auto const* plan = find_agent_node("plan");
    check(plan != nullptr, "plan can be resolved");
    auto const* build = find_agent_node("build");
    check(build != nullptr, "build can be resolved");
    check(find_agent_node("does-not-exist") == nullptr, "resolving an unknown agent returns null");

    {
        auto const plan_access = dana::read_only_access(dana::access::question | dana::access::todo);
        check(dana::covers(plan_access,
                           dana::access::read | dana::access::executable | dana::access::question | dana::access::lsp |
                             dana::access::todo),
              "plan access grants read, execution, question, lsp and todo");
        check(!dana::has(plan_access, dana::access::write), "plan access has no write bits");
        check(!dana::has(plan_access, dana::access::subagent), "plan access has no subagent bit");
        check(!dana::has(plan_access, dana::access::network), "plan access has no network bits");
        check(!dana::has(plan_access, dana::access::clipboard), "plan access has no clipboard bits");
        check(!dana::has(plan_access, dana::access::mcp), "plan access has no mcp bit");

        toolset tools;
        tools.set_access(plan_access);
        check(!tools.visible(find_tool("edit")), "plan hides edit");
        check(!tools.visible(find_tool("write")), "plan hides write");
        check(!tools.visible(find_tool("run")), "plan hides run");
        check(!tools.visible(find_tool("subagent")), "plan hides subagent");
        check(tools.visible(find_tool("read")), "plan sees read");
        check(tools.visible(find_tool("grep")), "plan sees grep");
        check(tools.visible(find_tool("question")), "plan sees question");
        check(tools.visible(find_tool("todowrite")), "plan sees todowrite");
        check(!tools.can_edit(), "plan is not editable");
    }

    {
        auto const explore_access = dana::read_only_access();
        check(dana::covers(explore_access, dana::access::read | dana::access::executable | dana::access::lsp),
              "explore access grants read, execution and lsp");
        check(!dana::has(explore_access, dana::access::question), "explore access has no question bit");
        check(!dana::has(explore_access, dana::access::todo), "explore access has no todo bit");
        check(!dana::has(explore_access, dana::access::subagent), "explore access has no subagent bit");
        check(!dana::has(explore_access, dana::access::write), "explore access has no write bits");

        toolset tools;
        tools.set_access(explore_access);
        check(!tools.visible(find_tool("edit")), "explore hides edit");
        check(!tools.visible(find_tool("question")), "explore hides question");
        check(!tools.visible(find_tool("subagent")), "explore hides subagent");
        check(!tools.visible(find_tool("todowrite")), "explore hides todowrite");
        check(tools.visible(find_tool("read")), "explore sees read");
        check(!tools.can_edit(), "explore is not editable");
    }

    if (build != nullptr) {
        toolset const all;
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
        std::string           reason;
        permission_gate const gate;
        check(dana::agents::allow(gate, make_call("edit"), reason), "an empty gate allows edit");
    }

    // Coroutines: a lazy task is driven to completion by `sync_wait`.
    check(dana::sync_wait(answer_task(41)) == 42, "task<int> returns its value");
    check_equal(dana::sync_wait(echo_task("hello")), "hello", "task<string> returns its value");

    if (failures != 0) {
        std::cerr << failures << " agent test(s) failed\n";
        return 1;
    }
    std::cout << "agent tests passed\n";
    return 0;
}
