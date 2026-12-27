// The provider-independent turn driver behind the agent loop: turn order, the
// tool feedback prompt, the no-call policy, exhaustion, failure and the
// per-result truncation. Every side effect is injected, so no provider or
// network is involved.

#include "../../agents/turn_driver.hpp"
#include "../../runtime/co_task.hpp"

#include <cstddef>
#include <iostream>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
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

    void check_equal(std::size_t actual, std::size_t expected, std::string_view what) {
        if (actual != expected) {
            std::cerr << "FAIL: " << what << "\n  expected: " << expected << "\n  actual:   " << actual << '\n';
            ++failures;
        }
    }

    dana::ai::turn_result answered(std::string text) {
        dana::ai::turn_result result;
        result.answer = std::move(text);
        return result;
    }

    void test_stops_without_calls() {
        std::vector<std::string>         prompts;
        dana::agents::loop_options const options;
        dana::agents::loop_io            io;
        io.turn = [&](std::string_view prompt) {
            prompts.emplace_back(prompt);
            return answered("done");
        };
        io.run_tools = [](std::string_view) {
            return std::optional<std::string>{};
        };

        auto const result = dana::sync_wait(dana::agents::run_turn_driver("task", options, io));
        check_equal(static_cast<std::size_t>(result.turns), std::size_t{1}, "one turn");
        check_equal(result.answer, "done", "the answer is the context");
        check_equal(result.transcript, "done\n", "the transcript holds the answer");
        check(!result.exhausted, "not exhausted");
        check(result.status == 0, "success");
        check_equal(prompts.size(), std::size_t{1}, "one prompt");
        check_equal(prompts.front(), "task", "the initial prompt is the task");
    }

    void test_feeds_tool_results_back() {
        std::vector<std::string>         prompts;
        std::vector<std::string>         seen;
        dana::agents::loop_options const options;
        dana::agents::loop_io            io;
        io.turn = [&](std::string_view prompt) {
            prompts.emplace_back(prompt);
            return answered(prompts.size() == 1 ? "calling" : "finished");
        };
        io.run_tools = [&](std::string_view answer) -> std::optional<std::string> {
            seen.emplace_back(answer);
            if (answer == "calling") {
                return "### Tool: read\nbody";
            }
            return std::nullopt;
        };

        auto const result = dana::sync_wait(dana::agents::run_turn_driver("task", options, io));
        check_equal(static_cast<std::size_t>(result.turns), std::size_t{2}, "two turns");
        check_equal(result.answer, "finished", "the last answer wins");
        check_equal(prompts.size(), std::size_t{2}, "two prompts");
        check_equal(prompts[1], "### Tool: read\nbody", "the tool block is the next prompt");
        check_equal(seen.size(), std::size_t{2}, "every answer is inspected");
        check_equal(result.transcript,
                    "calling\n\n### Tool: read\nbody\n\nfinished\n",
                    "the transcript folds every turn");
    }

    void test_native_tool_results_are_messages() {
        std::vector<std::string>         prompts;
        dana::agents::loop_options const options;
        dana::agents::loop_io            io;
        io.turn = [&](std::string_view prompt) {
            prompts.emplace_back(prompt);
            auto result = answered(prompts.size() == 1 ? "calling" : "finished");
            if (prompts.size() == 1) {
                result.calls.push_back(dana::ai::native_call{
                  .id        = "call_1",
                  .name      = "read",
                  .arguments = nlohmann::json::object(),
                });
            }
            return result;
        };
        io.run_native_tools = [](std::vector<dana::ai::native_call> const&) -> std::optional<std::string> {
            return "### Tool: read\nbody";
        };
        io.run_tools = [](std::string_view) -> std::optional<std::string> {
            return std::nullopt;
        };

        auto const result = dana::sync_wait(dana::agents::run_turn_driver("task", options, io));
        check_equal(static_cast<std::size_t>(result.turns), std::size_t{2}, "native: two turns");
        check_equal(prompts.size(), std::size_t{2}, "native: two prompts");
        check_equal(prompts[1], "", "native: tool results are not sent as a user prompt");
        check(result.transcript.contains("### Tool: read"), "native: transcript still records tool blocks");
    }

    void test_chat_transcript_replaces_call_json() {
        std::vector<std::string>         prompts;
        dana::agents::loop_options const options;
        dana::agents::loop_io            io;
        io.turn = [&](std::string_view prompt) {
            prompts.emplace_back(prompt);
            if (prompts.size() == 1) {
                return answered(
                  "Let me check.\n```json\n{\"tool\": \"cli\", \"input\": {\"command\": \"echo hi\"}}\n```");
            }
            return answered("finished");
        };
        io.run_tools = [](std::string_view answer) -> std::optional<std::string> {
            if (answer.contains("```json")) {
                return "### Tool: cli\nhi";
            }
            return std::nullopt;
        };

        auto const result = dana::sync_wait(dana::agents::run_turn_driver("task", options, io));
        check_equal(result.transcript,
                    "Let me check.\n\n### Tool: cli\nhi\n\nfinished\n",
                    "chat: the transcript replaces the call JSON with its result");
        check_equal(prompts[1], "### Tool: cli\nhi", "chat: next prompt still carries the result block");
    }

    void test_exhaustion() {
        int                        turns = 0;
        dana::agents::loop_options options;
        options.max_turns = 3;
        dana::agents::loop_io io;
        io.turn = [&](std::string_view) {
            ++turns;
            return answered("still calling");
        };
        io.run_tools = [](std::string_view) {
            return std::optional<std::string>{"### Tool: cli\nok"};
        };

        auto const result = dana::sync_wait(dana::agents::run_turn_driver("task", options, io));
        check_equal(static_cast<std::size_t>(turns), 3, "the turn budget is honoured");
        check(result.exhausted, "exhausted");
        check_equal(result.answer, "still calling", "the last answer is kept");
        check(result.status == 0, "exhaustion is not a failure");
    }

    void test_final_step_disables_tools() {
        dana::agents::loop_options options;
        options.max_turns        = 2;
        options.max_steps_prompt = "\nWRAP UP";
        dana::agents::loop_io io;

        std::vector<bool>        final_flags;
        std::vector<std::string> prompts;
        int                      tool_runs = 0;
        io.turn                            = [&](std::string_view prompt) {
            prompts.emplace_back(prompt);
            return answered("answer");
        };
        io.run_tools = [&](std::string_view) -> std::optional<std::string> {
            ++tool_runs;
            return "### Tool: cli\nok";
        };
        io.set_final_step = [&](bool final) {
            final_flags.push_back(final);
        };

        auto const result = dana::sync_wait(dana::agents::run_turn_driver("task", options, io));
        check_equal(final_flags.size(), std::size_t{2}, "final flag set every turn");
        check(!final_flags.at(0), "first step is not final");
        check(final_flags.at(1), "last step is final");
        check_equal(static_cast<std::size_t>(tool_runs), 1, "the wrap-up step never runs a tool");
        check(prompts.at(1).ends_with("WRAP UP"), "the wrap-up prompt is appended");
        check(result.exhausted, "the wrap-up step marks exhaustion");
    }

    void test_background_results_are_injected() {
        dana::agents::loop_options options;
        options.max_turns = 2;
        dana::agents::loop_io    io;
        std::vector<std::string> prompts;
        io.turn = [&](std::string_view prompt) {
            prompts.emplace_back(prompt);
            return answered("answer");
        };
        io.run_tools = [](std::string_view) {
            return std::optional<std::string>{"### Tool: cli\nok"};
        };
        io.pending_background = [] {
            return std::string{R"(<background-result kind="shell" id="s1">done</background-result>)"};
        };

        auto const result = dana::sync_wait(dana::agents::run_turn_driver("task", options, io));
        check_equal(prompts.size(), std::size_t{2}, "background: one turn per step");
        check(prompts.at(0).contains("<background-result"), "background: injected into the first step");
        check(prompts.at(1).contains("<background-result"), "background: injected into the next step");
        check(result.status == 0, "background: the loop still completes");
    }

    void test_unlimited_turns() {
        int                        turns = 0;
        dana::agents::loop_options options;
        options.max_turns = 0;
        dana::agents::loop_io io;
        io.turn = [&](std::string_view) {
            ++turns;
            return answered(turns < 100 ? "still calling" : "done");
        };
        io.run_tools = [&](std::string_view) -> std::optional<std::string> {
            if (turns >= 100) {
                return std::nullopt;
            }
            return "### Tool: cli\nok";
        };

        auto const result = dana::sync_wait(dana::agents::run_turn_driver("task", options, io));
        check_equal(static_cast<std::size_t>(turns), 100, "max_turns 0 does not cap the loop");
        check(!result.exhausted, "an unlimited loop is not exhausted");
        check_equal(result.answer, "done", "the final answer ends the loop");
    }

    void test_failed_turn() {
        dana::agents::loop_options const options;
        dana::agents::loop_io            io;
        io.turn = [](std::string_view) {
            dana::ai::turn_result result;
            result.status = 1;
            result.answer = "partial";
            return result;
        };
        io.run_tools = [](std::string_view) {
            return std::optional<std::string>{"unused"};
        };

        auto const result = dana::sync_wait(dana::agents::run_turn_driver("task", options, io));
        check(result.status != 0, "the failure is reported");
        check_equal(result.answer, "partial", "the partial answer is kept");
        check_equal(static_cast<std::size_t>(result.turns), std::size_t{1}, "the loop stops at the failure");
        check_equal(result.transcript, "partial\n", "the partial answer is in the transcript");
    }

    void test_status_callback() {
        std::string                streamed;
        dana::agents::loop_options options;
        options.show_tools = true;
        dana::agents::loop_io io;
        io.turn = [](std::string_view) {
            return answered("answer");
        };
        io.run_tools = [](std::string_view) {
            return std::optional<std::string>{"### Tool: cli\nok"};
        };
        io.status = [&](std::string_view text) {
            streamed += text;
        };

        // The non-final step calls run_tools once, so the status callback fires;
        // the final step is a wrap-up and never executes a call.
        options.max_turns = 2;
        (void) dana::sync_wait(dana::agents::run_turn_driver("task", options, io));
        check_equal(streamed, "### Tool: cli\nok", "the tool block is streamed when asked");
    }

    void test_truncate() {
        check_equal(dana::agents::truncate_tool_result("short", 400, std::size_t{64} * 1024),
                    "short",
                    "short text is untouched");

        std::string many;
        for (int i = 0; i < 10; ++i) {
            many += "line ";
            many += std::to_string(i);
            many += '\n';
        }
        auto const head = dana::agents::truncate_tool_result(many, 3, 0);
        check(head.starts_with("line 0\nline 1\nline 2\n"), "the head lines are kept");
        check(head.contains("[truncated: "), "a truncation note is appended");
        check(head.contains("first 3 lines kept"), "the note names the line cap");

        auto const bytes = dana::agents::truncate_tool_result(many, 0, 10);
        check(bytes.starts_with("line 0\nlin"), "the byte cap is honoured");
        check(bytes.contains("[truncated: "), "a byte truncation is noted");

        check_equal(dana::agents::truncate_tool_result(many, 0, 0), many, "no limits means no change");

        // A byte cap must never split a multibyte code point ("aé" is 3 bytes:
        // 'a', 0xC3, 0xA9). Cutting at 2 would keep the lead byte alone.
        auto const split = dana::agents::truncate_tool_result(
          "ab\xC3\xA9"
          "cd",
          0,
          3);
        check(split.starts_with("ab"), "truncation backs off to the code-point boundary");
        check(!split.contains('\xC3'), "a split lead byte is not emitted");

        // A complete sequence that fits is kept intact.
        auto const whole = dana::agents::truncate_tool_result(
          "a\xC3\xA9"
          "b",
          0,
          3);
        check(whole.starts_with("a\xC3\xA9"), "a complete multibyte sequence survives");
    }

    void test_truncate_blocks() {
        std::string blocks = "### Tool: read\n";
        for (int i = 0; i < 10; ++i) {
            blocks += "line ";
            blocks += std::to_string(i);
            blocks += '\n';
        }
        blocks += "### Tool: edit\nok\n";

        auto const out = dana::agents::truncate_tool_blocks(blocks, 3, 0);
        check(out.contains("### Tool: edit\nok\n"), "a later result survives when an earlier result is truncated");
        check(out.contains("first 3 lines kept"), "the earlier result is truncated");
    }

    void test_policy_nudge_and_keep_previous() {
        std::vector<std::string>         prompts;
        dana::agents::loop_options const options;
        dana::agents::loop_io            io;
        io.turn = [&](std::string_view prompt) {
            prompts.emplace_back(prompt);
            return answered(prompts.size() == 1 ? "first" : "second");
        };
        io.run_tools = [](std::string_view) {
            return std::optional<std::string>{};
        };

        dana::agents::turn_policy policy;
        int                       calls = 0;
        policy.on_no_tool_call          = [&](dana::agents::no_tool_call_context const&) {
            ++calls;
            if (calls == 1) {
                return dana::agents::no_tool_call_decision{
                  .action = dana::agents::no_tool_call_decision::kind::nudge,
                  .prompt = "nudge",
                };
            }
            return dana::agents::no_tool_call_decision{
              .action = dana::agents::no_tool_call_decision::kind::keep_previous,
              .prompt = {},
            };
        };

        auto const result = dana::sync_wait(dana::agents::run_turn_driver("task", options, io, policy));
        check_equal(static_cast<std::size_t>(result.turns), std::size_t{2}, "policy: two turns");
        check_equal(prompts[1], "nudge", "policy: nudge prompt is sent");
        check_equal(result.answer, "first", "policy: keep_previous restores the earlier answer");
    }

    void test_standard_refusal_retry() {
        std::vector<std::string>         prompts;
        dana::agents::loop_options const options;
        dana::agents::loop_io            io;
        io.turn = [&](std::string_view prompt) {
            prompts.emplace_back(prompt);
            if (prompts.size() == 1) {
                return answered("I can't access the workspace or the files.");
            }
            return answered(prompts.size() == 2 ? "calling" : "finished");
        };
        io.run_tools = [](std::string_view answer) -> std::optional<std::string> {
            if (answer == "calling") {
                return "### Tool: read\nbody";
            }
            return std::nullopt;
        };

        auto const result =
          dana::sync_wait(dana::agents::run_turn_driver("task", options, io, dana::agents::standard_policy(false)));
        check_equal(static_cast<std::size_t>(result.turns), std::size_t{3}, "refusal: retried once then recovers");
        check_equal(result.answer, "finished", "refusal: the retry can recover");
        check(prompts[1].starts_with("STOP."), "refusal: the retry sends the nudge");
    }

    void test_standard_refusal_gives_up() {
        int                              turns = 0;
        dana::agents::loop_options const options;
        dana::agents::loop_io            io;
        io.turn = [&](std::string_view) {
            ++turns;
            return answered("I cannot access the workspace.");
        };
        io.run_tools = [](std::string_view) {
            return std::optional<std::string>{};
        };

        auto const result =
          dana::sync_wait(dana::agents::run_turn_driver("task", options, io, dana::agents::standard_policy(false)));
        check_equal(static_cast<std::size_t>(turns), 4, "refusal: three retries then stop");
        check_equal(result.answer, "I cannot access the workspace.", "refusal: the refusal is the final answer");
    }

    void test_standard_typographic_refusal_is_retried() {
        std::vector<std::string>         prompts;
        dana::agents::loop_options const options;
        dana::agents::loop_io            io;
        io.turn = [&](std::string_view prompt) {
            prompts.emplace_back(prompt);
            if (prompts.size() == 1) {
                // U+2019, the apostrophe a model commonly emits.
                return answered("I can\u2019t access the workspace or the files.");
            }
            return answered(prompts.size() == 2 ? "calling" : "finished");
        };
        io.run_tools = [](std::string_view answer) -> std::optional<std::string> {
            if (answer == "calling") {
                return "### Tool: read\nbody";
            }
            return std::nullopt;
        };

        auto const result =
          dana::sync_wait(dana::agents::run_turn_driver("task", options, io, dana::agents::standard_policy(false)));
        check_equal(static_cast<std::size_t>(result.turns), std::size_t{3}, "typographic refusal: retried");
        check_equal(result.answer, "finished", "typographic refusal: the retry can recover");
    }

    void test_standard_wasnt_able_is_retried() {
        std::vector<std::string>         prompts;
        dana::agents::loop_options const options;
        dana::agents::loop_io            io;
        io.turn = [&](std::string_view prompt) {
            prompts.emplace_back(prompt);
            if (prompts.size() == 1) {
                return answered("I wasn\u2019t able to apply the requested changes in this turn.");
            }
            return answered(prompts.size() == 2 ? "calling" : "finished");
        };
        io.run_tools = [](std::string_view answer) -> std::optional<std::string> {
            if (answer == "calling") {
                return "### Tool: edit\nbody";
            }
            return std::nullopt;
        };

        auto const result =
          dana::sync_wait(dana::agents::run_turn_driver("task", options, io, dana::agents::standard_policy(false)));
        check_equal(static_cast<std::size_t>(result.turns), std::size_t{3}, "wasn't able: retried");
        check_equal(result.answer, "finished", "wasn't able: the retry can recover");
    }

    void test_standard_code_answer_is_nudged() {
        std::vector<std::string>         prompts;
        dana::agents::loop_options const options;
        dana::agents::loop_io            io;
        io.turn = [&](std::string_view prompt) {
            prompts.emplace_back(prompt);
            if (prompts.size() == 1) {
                return answered("```cpp\nint value = 1;\n```");
            }
            return answered(prompts.size() == 2 ? "calling" : "finished");
        };
        io.run_tools = [](std::string_view answer) -> std::optional<std::string> {
            if (answer == "calling") {
                return "### Tool: edit\nbody";
            }
            return std::nullopt;
        };

        auto const result =
          dana::sync_wait(dana::agents::run_turn_driver("task", options, io, dana::agents::standard_policy(true)));
        check_equal(static_cast<std::size_t>(result.turns), std::size_t{3}, "patch answer: retried");
        check_equal(result.answer, "finished", "patch answer: the retry can recover");
    }

    void test_standard_completion_marker_keeps_previous_answer() {
        dana::agents::loop_options const options;
        dana::agents::loop_io            io;
        int                              turns = 0;
        io.turn                                = [&](std::string_view) {
            ++turns;
            if (turns == 1) {
                return answered("```cpp\npatch\n```");
            }
            return answered("DONE\n");
        };
        io.run_tools = [](std::string_view) {
            return std::optional<std::string>{};
        };

        auto const result =
          dana::sync_wait(dana::agents::run_turn_driver("task", options, io, dana::agents::standard_policy(true, 1)));
        check_equal(static_cast<std::size_t>(result.turns), std::size_t{2}, "marker: ends the loop");
        check_equal(result.answer, "```cpp\npatch\n```", "marker: the previous answer is kept");
    }

    void test_standard_site_tools_are_nudged() {
        std::vector<std::string>         prompts;
        dana::agents::loop_options const options;
        dana::agents::loop_io            io;
        io.turn = [&](std::string_view prompt) {
            prompts.emplace_back(prompt);
            dana::ai::turn_result result;
            if (prompts.size() == 1) {
                result.used_site_tools = true;
                result.answer          = "DONE";
                return result;
            }
            result.answer = prompts.size() == 2 ? "calling" : "finished";
            return result;
        };
        io.run_tools = [](std::string_view answer) -> std::optional<std::string> {
            if (answer == "calling") {
                return "### Tool: edit\nbody";
            }
            return std::nullopt;
        };

        auto const result =
          dana::sync_wait(dana::agents::run_turn_driver("task", options, io, dana::agents::standard_policy(false)));
        check_equal(static_cast<std::size_t>(result.turns), std::size_t{3}, "site tools: trigger a retry");
        check_equal(result.answer, "finished", "site tools: the retry can recover");
    }

    void test_standard_no_action_is_nudged() {
        std::vector<std::string>         prompts;
        dana::agents::loop_options const options;
        dana::agents::loop_io            io;
        io.turn = [&](std::string_view prompt) {
            prompts.emplace_back(prompt);
            if (prompts.size() == 1) {
                return answered("I have not read the files yet, so I cannot fix them.");
            }
            return answered(prompts.size() == 2 ? "calling" : "finished");
        };
        io.run_tools = [](std::string_view answer) -> std::optional<std::string> {
            if (answer == "calling") {
                return "### Tool: read\nbody";
            }
            return std::nullopt;
        };

        auto const result =
          dana::sync_wait(dana::agents::run_turn_driver("task", options, io, dana::agents::standard_policy(true)));
        check_equal(static_cast<std::size_t>(result.turns), std::size_t{3}, "no action: retried");
        check_equal(result.answer, "finished", "no action: the retry can recover");
    }

    void test_standard_failed_tool_does_not_complete() {
        std::vector<std::string>         prompts;
        dana::agents::loop_options const options;
        bool                             failed = false;
        dana::agents::loop_io            io;
        io.turn = [&](std::string_view prompt) {
            prompts.emplace_back(prompt);
            if (prompts.size() == 2) {
                return answered("DONE");
            }
            if (prompts.size() == 3) {
                return answered("fixed");
            }
            return answered(prompts.size() == 4 ? "finished" : "calling");
        };
        io.run_tools = [&](std::string_view answer) -> std::optional<std::string> {
            if (answer == "calling") {
                failed = true;
                return "### Tool: edit\nStatus: failed (exit 1)";
            }
            if (answer == "fixed") {
                failed = false;
                return "### Tool: edit\nStatus: ok";
            }
            return std::nullopt;
        };
        io.tools_failed = [&failed] {
            return failed;
        };

        auto const result =
          dana::sync_wait(dana::agents::run_turn_driver("task", options, io, dana::agents::standard_policy(false)));
        check_equal(static_cast<std::size_t>(result.turns), std::size_t{4}, "failed edit: DONE is retried");
        check_equal(result.answer, "finished", "failed edit: the retry can recover");
        check(prompts[2].contains("last tool call failed"), "failed edit: the nudge names the failure");
    }

    void test_standard_plain_answer_is_not_retried() {
        int                              turns = 0;
        dana::agents::loop_options const options;
        dana::agents::loop_io            io;
        io.turn = [&](std::string_view) {
            ++turns;
            return answered("done");
        };
        io.run_tools = [](std::string_view) {
            return std::optional<std::string>{};
        };

        auto const result =
          dana::sync_wait(dana::agents::run_turn_driver("task", options, io, dana::agents::standard_policy(false)));
        check_equal(static_cast<std::size_t>(turns), 1, "plain answer: ends the loop");
        check_equal(result.answer, "done", "plain answer: the answer is kept");
    }

} // namespace

int main() {
    test_stops_without_calls();
    test_feeds_tool_results_back();
    test_native_tool_results_are_messages();
    test_chat_transcript_replaces_call_json();
    test_exhaustion();
    test_final_step_disables_tools();
    test_background_results_are_injected();
    test_unlimited_turns();
    test_failed_turn();
    test_status_callback();
    test_policy_nudge_and_keep_previous();
    test_standard_refusal_retry();
    test_standard_refusal_gives_up();
    test_standard_typographic_refusal_is_retried();
    test_standard_wasnt_able_is_retried();
    test_standard_code_answer_is_nudged();
    test_standard_completion_marker_keeps_previous_answer();
    test_standard_site_tools_are_nudged();
    test_standard_no_action_is_nudged();
    test_standard_failed_tool_does_not_complete();
    test_standard_plain_answer_is_not_retried();
    test_truncate();
    test_truncate_blocks();

    if (failures != 0) {
        std::cerr << failures << " failure(s)\n";
        return 1;
    }
    std::cout << "agent_loop: all checks passed\n";
    return 0;
}
