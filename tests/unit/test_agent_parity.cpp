// Agent parity invariants: the first request is split into a system part (the
// agent prompt, workspace header and rules) and a user part (the task), the
// combined builder stays byte-identical for chat transports, and the durable
// transcript helpers never orphan a tool result.
//
// These are the Phase 0 golden invariants; later phases extend the same file.

#include "../../agents/agent.hpp"
#include "../../agents/bridge.hpp"
#include "../../agents/catalog.hpp"
#include "../../agents/tool_runner.hpp"
#include "../../ai/transcript.hpp"
#include "../../runtime/facts.hpp"
#include "../../runtime/stage.hpp"

#include <iostream>
#include <string>
#include <string_view>

namespace {

    int failures = 0;

    void check(bool condition, std::string_view what) {
        if (!condition) {
            std::cerr << "FAIL: " << what << '\n';
            ++failures;
        }
    }

    void check_contains(std::string_view haystack, std::string_view needle, std::string_view what) {
        if (haystack.find(needle) == std::string_view::npos) {
            std::cerr << "FAIL: " << what << "\n  missing: " << needle << '\n';
            ++failures;
        }
    }

    void check_absent(std::string_view haystack, std::string_view needle, std::string_view what) {
        if (haystack.find(needle) != std::string_view::npos) {
            std::cerr << "FAIL: " << what << "\n  unexpected: " << needle << '\n';
            ++failures;
        }
    }

    struct fixture {
        dana::facts        prior;
        dana::environment  env;
        dana::stdin_source in;

        [[nodiscard]] dana::view make() {
            return dana::view{
              .name   = "test",
              .args   = {},
              .text   = "do the thing",
              .prior_ = &prior,
              .env_   = &env,
              .in_    = &in};
        }
    };

    void test_system_user_split() {
        fixture ctx;
        auto    v = ctx.make();

        dana::agents::agent_config config;
        dana::agents::toolset      tools;
        dana::alias::table const   aliases;
        std::string_view const     instructions = "You are a test agent.";

        auto const system = dana::agents::build_agent_system(v, tools, config, aliases, true, instructions);
        auto const user   = dana::agents::build_agent_user(v, tools, aliases, true, "", true, false);

        check_contains(system, "# Agent", "system: has the agent header");
        check_contains(system, instructions, "system: carries the instructions");
        check_contains(system, "Rules:", "system: carries the shared rules");
        check_absent(system, "# Task", "system: does not carry the task");

        check_contains(user, "# Task", "user: has the task header");
        check_contains(user, "do the thing", "user: carries the task text");
        check_absent(user, "# Agent", "user: does not repeat the agent header");
        check_absent(user, "Rules:", "user: does not repeat the rules");
        check_absent(user, instructions, "user: does not repeat the instructions");
    }

    void test_combined_message_matches_split() {
        fixture ctx;
        auto    v = ctx.make();

        dana::agents::agent_config config;
        dana::agents::toolset      tools;
        dana::alias::table const   aliases;
        std::string_view const     instructions = "You are a test agent.";

        auto const combined =
          dana::agents::build_agent_message(v, tools, config, aliases, false, "", true, false, instructions);
        auto const system = dana::agents::build_agent_system(v, tools, config, aliases, false, instructions);
        auto const user   = dana::agents::build_agent_user(v, tools, aliases, false, "", true, false);

        check(combined == system + user, "combined: system + user concatenation is byte-identical");
    }

    void test_catalog_only_in_text_user() {
        fixture ctx;
        auto    v = ctx.make();

        dana::agents::toolset    tools;
        dana::alias::table const aliases;
        std::string const        catalog = "### Tool: read\nread a file\n";

        auto const native_user = dana::agents::build_agent_user(v, tools, aliases, true, catalog, true, true);
        check_absent(native_user, "### Tool: read", "native user: no text catalog");

        auto const text_user = dana::agents::build_agent_user(v, tools, aliases, false, catalog, true, true);
        check_contains(text_user, "### Tool: read", "text user: carries the catalog");
    }

    void test_repair_answers_every_call() {
        using nlohmann::json;
        json messages = json::array();
        messages.push_back({
          {      "role","assistant" },
          {"tool_calls",
           json::array({
           {{"id", "call_a"}, {"type", "function"}, {"function", {{"name", "read"}, {"arguments", "{}"}}}},
           {{"id", "call_b"}, {"type", "function"}, {"function", {{"name", "read"}, {"arguments", "{}"}}}},
           })},
        });
        messages.push_back({
          {        "role",   "tool"},
          {"tool_call_id", "call_a"},
          {     "content",     "ok"}
        });

        auto const repaired = dana::ai::transcript::repair(messages);
        auto const answered = dana::ai::transcript::answered_call_ids(repaired);
        check(answered.size() == 2, "repair: every call has a result");
        check(answered.at(0) == "call_a" && answered.at(1) == "call_b", "repair: results keep call order");
    }

    void test_trim_never_starts_with_tool() {
        using nlohmann::json;
        json messages = json::array();
        messages.push_back({
          {   "role", "user"},
          {"content",   "hi"}
        });
        messages.push_back({
          {      "role","assistant" },
          {"tool_calls",
           json::array({
           {{"id", "call_a"}, {"type", "function"}, {"function", {{"name", "read"}, {"arguments", "{}"}}}},
           })},
        });
        messages.push_back({
          {        "role",   "tool"},
          {"tool_call_id", "call_a"},
          {     "content",     "ok"}
        });

        auto const trimmed = dana::ai::transcript::trim(messages, 1);
        check(trimmed.empty() || trimmed.front().value("role", "") != "tool",
              "trim: never starts with an orphan tool result");
    }

    void test_build_instructions_follow_toolset() {
        fixture ctx;
        auto    v = ctx.make();

        auto agent = dana::agents::create_agent("build");
        check(agent != nullptr, "build: the agent is registered");
        if (!agent) {
            return;
        }

        dana::agents::agent_context context(v, agent->info(), v.text);
        context.set_native(true);

        dana::agents::toolset editing;
        context.set_tools_visible(editing);
        auto const writable = agent->instructions(context);
        check_contains(writable, "coding agent", "build: native instructions");
        check_contains(writable, "may modify files", "build: writable variant");

        dana::agents::toolset read_only;
        read_only.exclude(dana::agents::find_tool("edit"));
        read_only.exclude(dana::agents::find_tool("write"));
        context.set_tools_visible(read_only);
        auto const readonly = agent->instructions(context);
        check_contains(readonly, "read-only", "build: read-only variant");
        check_absent(readonly, "may modify files", "build: no edit claim without edit tools");
    }

    void test_subagents_are_registered() {
        check(dana::agents::find_agent_info("general") != nullptr, "general: registered");
        check(dana::agents::find_agent_info("explore") != nullptr, "explore: registered");
        check(dana::agents::find_agent_info("plan") != nullptr, "plan: registered");
    }

} // namespace

int main() {
    test_system_user_split();
    test_combined_message_matches_split();
    test_catalog_only_in_text_user();
    test_build_instructions_follow_toolset();
    test_subagents_are_registered();
    test_repair_answers_every_call();
    test_trim_never_starts_with_tool();

    if (failures != 0) {
        std::cerr << failures << " agent parity test(s) failed\n";
        return 1;
    }
    std::cout << "agent parity tests passed\n";
    return 0;
}
