// Durable structured-transcript helpers (Phase 5): repair an interrupted turn,
// trim without orphaning a tool result, and report answered call ids.
#include "../../ai/transcript.hpp"

#include <cstdio>
#include <nlohmann/json.hpp>
#include <print>
#include <string>
#include <vector>

using namespace dana::ai;

namespace {

    int failures = 0;

    void check(bool cond, char const* what) {
        if (!cond) {
            std::println(stderr, "FAIL: {}", what);
            ++failures;
        }
    }

    nlohmann::json user(std::string text) {
        return {
          {   "role",          "user"},
          {"content", std::move(text)},
        };
    }

    nlohmann::json assistant_call(std::string id, std::string name) {
        return {
          {"role", "assistant"},
          {"content", ""},
          {
           "tool_calls", nlohmann::json::array({
              {
                {"id", std::move(id)},
                {"type", "function"},
                {"function", {{"name", std::move(name)}, {"arguments", "{}"}}},
              },
            }),
           },
        };
    }

    nlohmann::json tool(std::string id, std::string content) {
        return {
          {        "role",             "tool"},
          {"tool_call_id",      std::move(id)},
          {     "content", std::move(content)},
        };
    }

    void test_is_structured() {
        check(!transcript::is_structured(nlohmann::json::object()), "object is not a transcript");
        check(!transcript::is_structured(nlohmann::json::array({nlohmann::json{{"text", "x"}}})),
              "a message without role is not structured");
        check(transcript::is_structured(nlohmann::json::array({user("hi")})), "a role/content array is structured");
        check(transcript::is_structured(nlohmann::json::array()), "an empty array is structured");
    }

    void test_repair_interrupted() {
        // The process died after the assistant tool_calls message but before the
        // tool result was persisted.
        nlohmann::json const messages = nlohmann::json::array({
          user("do it"),
          assistant_call("call_0", "read"),
        });
        auto const           repaired = transcript::repair(messages);
        check(repaired.size() == 3, "repair appends a synthetic tool result");
        check(repaired[2].value("role", "") == "tool", "the synthetic message is a tool result");
        check(repaired[2].value("tool_call_id", "") == "call_0", "the synthetic result answers the call id");
        check(repaired[2].value("content", "").contains("interrupted"), "the synthetic result is marked interrupted");
        check(transcript::answered_call_ids(repaired) == std::vector<std::string>{"call_0"},
              "the repaired call is answered");

        // A complete pair is left untouched.
        nlohmann::json const complete = nlohmann::json::array({
          user("do it"),
          assistant_call("call_0", "read"),
          tool("call_0", "contents"),
        });
        auto const           same     = transcript::repair(complete);
        check(same == complete, "a complete transcript is unchanged");
    }

    void test_repair_partial() {
        // Two calls issued, only one answered.
        nlohmann::json message = assistant_call("call_0", "read");
        message["tool_calls"].push_back({
          {      "id",                                "call_1"},
          {    "type",                              "function"},
          {"function", {{"name", "glob"}, {"arguments", "{}"}}},
        });
        nlohmann::json const messages = nlohmann::json::array({user("go"), message, tool("call_0", "ok")});
        auto const           repaired = transcript::repair(messages);
        check(repaired.size() == 4, "repair adds only the missing result");
        check(repaired[3].value("tool_call_id", "") == "call_1", "the missing id is filled in");
    }

    void test_trim() {
        nlohmann::json messages = nlohmann::json::array();
        for (int i = 0; i < 10; ++i) {
            messages.push_back(user("u" + std::to_string(i)));
            messages.push_back(assistant_call("call_" + std::to_string(i), "read"));
            messages.push_back(tool("call_" + std::to_string(i), "r" + std::to_string(i)));
        }
        auto const trimmed = transcript::trim(messages, 4);
        check(trimmed.size() <= 4, "trim keeps at most the requested count");
        check(!trimmed.empty(), "trim keeps something");
        // The kept window must not start with an orphan tool result.
        check(trimmed.front().value("role", "") != "tool", "trim never starts with a tool result");
        check(trimmed.back().value("role", "") == "tool", "trim keeps the newest result");

        check(transcript::trim(messages, 100) == messages, "a short transcript is unchanged");
        check(transcript::trim(messages, 0).empty(), "trim to zero is empty");
    }

    void test_answered_ids() {
        nlohmann::json const messages = nlohmann::json::array({
          user("go"),
          assistant_call("call_0", "read"),
          tool("call_0", "a"),
          assistant_call("call_1", "glob"),
          tool("call_1", "b"),
        });
        auto const           ids      = transcript::answered_call_ids(messages);
        check(ids.size() == 2, "answered ids collects every tool result");
        check(ids[0] == "call_0" && ids[1] == "call_1", "answered ids preserves order");
        check(transcript::answered_call_ids(nlohmann::json::array()).empty(), "no messages means no ids");
    }

} // namespace

int main() {
    test_is_structured();
    test_repair_interrupted();
    test_repair_partial();
    test_trim();
    test_answered_ids();
    if (failures != 0) {
        std::println(stderr, "{} transcript checks failed", failures);
        return 1;
    }
    std::puts("all transcript tests passed");
    return 0;
}
