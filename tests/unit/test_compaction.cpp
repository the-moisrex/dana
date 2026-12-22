// Model-aware context compaction (Phase 7): token estimation, whole-unit
// trimming without orphaning a tool result, focal retention, chat tool-block
// summarization, and the final hard budget.
#include "../../ai/compaction.hpp"

#include <cstdio>
#include <nlohmann/json.hpp>
#include <print>
#include <string>
#include <unordered_set>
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
          {"content", std::move(text)}
        };
    }

    nlohmann::json assistant(std::string text) {
        return {
          {   "role",     "assistant"},
          {"content", std::move(text)}
        };
    }

    nlohmann::json assistant_call(std::string id, std::string name) {
        return {
          {      "role","assistant"                        },
          {   "content",          ""},
          {"tool_calls",
           nlohmann::json::array({
           {{"id", std::move(id)},
           {"type", "function"},
           {"function", {{"name", std::move(name)}, {"arguments", "{}"}}}},
           })                       },
        };
    }

    nlohmann::json tool(std::string id, std::string content) {
        return {
          {        "role",             "tool"},
          {"tool_call_id",      std::move(id)},
          {     "content", std::move(content)}
        };
    }

    compaction::budget small_budget(std::size_t available) {
        compaction::budget limits;
        limits.context_tokens      = available + 100;
        limits.reserved_completion = 50;
        limits.safety_margin       = 50;
        return limits;
    }

    // Every `tool` message must be preceded by an assistant message that
    // advertises its id; otherwise the provider rejects the request.
    bool no_orphans(nlohmann::json const& messages) {
        std::unordered_set<std::string> advertised;
        for (auto const& message : messages) {
            auto const role = message.value("role", "");
            if (role == "assistant" && message.contains("tool_calls")) {
                for (auto const& call : message["tool_calls"]) {
                    advertised.insert(call.value("id", ""));
                }
            }
            if (role == "tool" && !advertised.contains(message.value("tool_call_id", ""))) {
                return false;
            }
        }
        return true;
    }

    void test_estimate() {
        check(compaction::estimate_tokens("") == 0, "empty text costs nothing");
        check(compaction::estimate_tokens("abcd") >= 2, "a token estimate is non-trivial");
        check(compaction::estimate_tokens("abcdefghijkl") > compaction::estimate_tokens("abcdef"),
              "the estimate grows with the text");
    }

    void test_budget() {
        compaction::budget limits;
        check(!enabled(limits), "a zero window disables compaction");
        limits.context_tokens      = 1000;
        limits.reserved_completion = 100;
        limits.safety_margin       = 100;
        limits.fixed_tokens        = 200;
        check(available(limits) == 600, "available subtracts every reserve");

        limits.context_tokens = 300;
        check(available(limits) == 0, "available never goes negative");
    }

    void test_under_budget_unchanged() {
        nlohmann::json const messages = nlohmann::json::array({user("hi"), assistant("hello")});
        auto const           report   = compaction::compact_messages(messages, small_budget(10'000));
        check(!report.changed, "a transcript under budget is unchanged");
        check(report.messages == messages, "the unchanged transcript is identical");
    }

    void test_drops_whole_units() {
        nlohmann::json messages = nlohmann::json::array();
        for (int i = 0; i < 8; ++i) {
            messages.push_back(user("task " + std::to_string(i) + std::string(200, 'x')));
            messages.push_back(assistant_call("call_" + std::to_string(i), "read"));
            messages.push_back(tool("call_" + std::to_string(i), std::string(200, 'y')));
        }
        messages.push_back(user("final task"));

        auto const report = compaction::compact_messages(messages, small_budget(300));
        check(report.changed, "an over-budget transcript is compacted");
        check(report.after <= 300, "the result fits the budget");
        check(report.messages.back() == messages.back(), "the newest unit is always kept");
        check(no_orphans(report.messages), "no tool result is orphaned");
        check(report.dropped_messages > 0, "the report counts dropped messages");
        check(report.messages.front().value("role", "") == "user" &&
                report.messages.front().value("content", "").find("compacted") != std::string::npos,
              "a summary records the dropped material");
    }

    void test_llm_summarizes_dropped_units() {
        nlohmann::json messages = nlohmann::json::array();
        for (int i = 0; i < 8; ++i) {
            messages.push_back(user("task " + std::to_string(i) + std::string(200, 'x')));
            messages.push_back(assistant_call("call_" + std::to_string(i), "read"));
            messages.push_back(tool("call_" + std::to_string(i), std::string(200, 'y')));
        }
        messages.push_back(user("final task"));

        int                 calls = 0;
        std::string         seen;
        compaction::options opt;
        opt.summarize = [&](std::string_view text) {
            ++calls;
            seen = std::string(text);
            return std::string{"SUMMARY: keep going"};
        };

        auto const report = compaction::compact_messages(messages, small_budget(300), opt);
        check(calls == 1, "the summarizer is called once");
        check(seen.find("task 0") != std::string::npos, "the summarizer sees the dropped units");
        check(report.messages.front().value("content", "").find("SUMMARY: keep going") != std::string::npos,
              "the summary replaces the dropped units");
        check(no_orphans(report.messages), "summarization does not orphan tool results");
    }

    void test_llm_summary_falls_back() {
        nlohmann::json messages = nlohmann::json::array();
        for (int i = 0; i < 8; ++i) {
            messages.push_back(user("task " + std::to_string(i) + std::string(200, 'x')));
            messages.push_back(assistant_call("call_" + std::to_string(i), "read"));
            messages.push_back(tool("call_" + std::to_string(i), std::string(200, 'y')));
        }
        messages.push_back(user("final task"));

        compaction::options opt;
        opt.summarize = [](std::string_view) {
            return std::string{};
        };

        auto const report = compaction::compact_messages(messages, small_budget(300), opt);
        check(report.messages.front().value("content", "").find("compacted") != std::string::npos,
              "an empty summary falls back to the deterministic marker");
    }

    void test_llm_summarizes_chat_blocks() {
        std::string text = "intro prose\n";
        for (int i = 0; i < 6; ++i) {
            text += "### Tool: read\nresult " + std::to_string(i) + ' ' + std::string(120, 'r') + "\n";
        }
        text += "closing prose\n";

        int                 calls = 0;
        compaction::options opt;
        opt.summarize = [&](std::string_view) {
            ++calls;
            return std::string{"CHAT SUMMARY"};
        };

        auto const report = compaction::compact_text(text, small_budget(120), opt);
        check(calls == 1, "the chat summarizer is called once");
        check(report.text.find("### Tool: summary") != std::string::npos, "old blocks become a summary block");
        check(report.text.find("CHAT SUMMARY") != std::string::npos, "the LLM summary is used");
        check(report.text.find("result 5") != std::string::npos, "the newest tool block is kept");
    }

    void test_focal_result_is_pinned() {
        nlohmann::json messages = nlohmann::json::array({
          user("old task"),
          assistant_call("call_0", "read"),
          tool("call_0", "src/focus.cpp:12: error: boom\n" + std::string(300, 'z')),
        });
        for (int i = 0; i < 6; ++i) {
            messages.push_back(user("later " + std::to_string(i) + std::string(200, 'x')));
            messages.push_back(assistant("answer " + std::to_string(i)));
        }

        compaction::options opt;
        opt.focus         = {"src/focus.cpp:12"};
        auto const report = compaction::compact_messages(messages, small_budget(300), opt);
        check(report.changed, "the focal transcript is compacted");
        bool kept = false;
        for (auto const& message : report.messages) {
            if (message.value("role", "") == "tool" &&
                message.value("content", "").find("src/focus.cpp") != std::string::npos)
            {
                kept = true;
            }
        }
        check(kept, "a focal tool result is retained");
        check(no_orphans(report.messages), "pinning does not orphan the focal result");
    }

    void test_hard_budget_truncates_text() {
        nlohmann::json const messages = nlohmann::json::array({assistant("working"), user(std::string(4000, 'a'))});
        auto const           report   = compaction::compact_messages(messages, small_budget(200));
        check(report.changed, "an oversized message is compacted");
        check(report.after <= 200, "the hard budget is enforced");
        check(report.messages.back().value("content", "").find("truncated") != std::string::npos,
              "the truncation is explicit");
    }

    void test_text_blocks() {
        std::string text = "intro prose\n";
        for (int i = 0; i < 6; ++i) {
            text += "### Tool: read\nresult " + std::to_string(i) + ' ' + std::string(120, 'r') + "\n";
        }
        text += "closing prose\n";

        auto const report = compaction::compact_text(text, small_budget(120));
        check(report.changed, "an over-budget chat transcript is compacted");
        check(report.text.find("intro prose") != std::string::npos, "leading prose is untouched");
        check(report.text.find("closing prose") != std::string::npos, "trailing prose is untouched");
        check(report.text.find("### Tool: compacted") != std::string::npos, "old blocks become one summary");
        check(report.text.find("result 5") != std::string::npos, "the newest tool block is kept");
        check(report.text.find("result 0") == std::string::npos, "the oldest tool block is dropped");
        check(report.dropped_blocks > 0, "the report counts dropped blocks");
    }

    void test_text_under_budget() {
        std::string const text   = "prose\n### Tool: read\nsmall\n";
        auto const        report = compaction::compact_text(text, small_budget(10'000));
        check(!report.changed, "a chat transcript under budget is unchanged");
        check(report.text == text, "the unchanged text is identical");
    }

    void test_compress_without_fences() {
        compaction::options opt;
        std::string const   text = "plain tool output\n";
        check(compaction::compress_fenced(text, opt) == text, "text without fences is not compressed");
    }

} // namespace

int main() {
    test_estimate();
    test_budget();
    test_under_budget_unchanged();
    test_drops_whole_units();
    test_llm_summarizes_dropped_units();
    test_llm_summary_falls_back();
    test_llm_summarizes_chat_blocks();
    test_focal_result_is_pinned();
    test_hard_budget_truncates_text();
    test_text_blocks();
    test_text_under_budget();
    test_compress_without_fences();

    if (failures != 0) {
        std::println(stderr, "{} compaction check(s) failed", failures);
        return 1;
    }
    std::println("all compaction tests passed");
    return 0;
}
