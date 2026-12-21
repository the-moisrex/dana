#pragma once

// The provider-independent turn driver: send the task, read the answer, run
// the tool calls it contains, feed the results back, repeat until the model
// answers without a call (or the turn budget runs out).
//
// Everything with a side effect is injected, so the driver itself is pure logic
// and unit-testable without a provider. Policy decisions about a turn that made
// no tool call (chat nudging, refusal retries, completion markers) belong to the
// agent and arrive through `turn_policy`.

#include "../ai/cli.hpp"
#include "../runtime/co_task.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace dana::agents {

    struct [[nodiscard]] loop_options {
        // Hard stop; 0 means no turn cap. The native/API loop leaves this at 0
        // and relies on compaction, while the web/chat loop sets 25. A model
        // that never stops calling tools is also bounded by the repeat-call
        // guard and the context budget.
        int max_turns = 0;

        // Per-turn call cap (0 = unlimited). Excess calls are dropped with a note
        // that names them, so the model resends only those.
        std::size_t max_calls_per_turn = 64;
        // Per-result truncation, so one big file read cannot poison the context.
        std::size_t tool_head_lines    = 400;
        std::size_t tool_max_bytes     = std::size_t{64} * 1024;
        // Final context is the whole loop instead of only the last answer.
        bool transcript                = false;
        // Print each tool result on stderr as well as feeding it to the model.
        bool show_tools                = false;
        // Prepended to every tool-result turn. Web providers keep their own
        // agent prompt in the conversation, so a short reminder that the task
        // is still running and that the tools are the ones from the first
        // message keeps the model from declaring them unavailable.
        std::string tool_result_prefix;
        // Context compaction. `context_tokens` is the model window (0 = the
        // provider/mode default). The loop keeps the chat tool blocks inside
        // this budget and compacts the final transcript.
        std::size_t              context_tokens      = 0;
        std::size_t              reserved_completion = 4096;
        std::size_t              safety_margin       = 1024;
        std::vector<std::string> focus;
        // Optional LLM summarizer used by compaction when the context window is
        // running out. Empty means the deterministic drop/compress/truncate
        // cascade only.
        std::function<std::string(std::string_view)> summarize;
        // Appended to the prompt of the final allowed step. Native transports
        // also set `toolChoice: "none"`, so the model summarizes instead of
        // calling another tool.
        std::string max_steps_prompt =
          "\n\nYou have reached the step limit. Do not call any more tools. Summarize what you did and what "
          "remains, and finish with a plain answer.\n";
    };

    struct [[nodiscard]] loop_io {
        // One assistant turn. `status != 0` aborts the loop.
        std::function<ai::turn_result(std::string_view)> turn;
        // Execute the calls in an answer. nullopt means "no calls": the loop is done.
        std::function<std::optional<std::string>(std::string_view)> run_tools;
        // Execute native provider calls. The callback appends the tool results to
        // the provider conversation and returns the model-facing blocks, or
        // nullopt when there were none. When unset, native calls are ignored.
        std::function<std::optional<std::string>(std::vector<ai::native_call> const&)> run_native_tools;
        // True when the most recent `run_tools` batch had a failed call. A
        // completion marker after a failed edit is premature, so the loop
        // nudges instead of stopping.
        std::function<bool()> tools_failed;
        // True when the user declined a call (or a hard policy deny stopped the
        // batch). The loop ends the turn instead of feeding the refusal back.
        std::function<bool()> tools_cancelled;
        // Called after a successful turn and before its tool calls run, so the
        // assistant message (and any native `tool_calls`) is durably persisted.
        // A resumed session can then repair an interrupted turn instead of
        // re-executing it.
        std::function<void()> after_turn;
        // Progress lines for stderr (never part of the chain context).
        std::function<void(std::string_view)> status;
        // Toggle the final-step mode (native `toolChoice: "none"`). Called at
        // the start of every turn, so a resumed session resets it.
        std::function<void(bool)> set_final_step;
        // Any finished background jobs, formatted as `<background-result>`
        // user-role text. Called before every turn; empty means none.
        std::function<std::string()> pending_background;
    };

    // What the driver tells an agent's policy about a turn that made no tool
    // call.
    struct [[nodiscard]] no_tool_call_context {
        std::string_view answer;
        bool             used_site_tools = false;
        bool             acted           = false;
        bool             tools_failed    = false;
        int              refusals        = 0;
        std::string_view last_answer;
    };

    // todo: do we need this?
    struct [[nodiscard]] no_tool_call_decision {
        enum struct [[nodiscard]] kind : std::uint8_t {
            finish,
            nudge,
            keep_previous,
        };

        kind        action = kind::finish;
        std::string prompt;
    };

    // todo: do we need this?
    struct [[nodiscard]] turn_policy {
        // Decide what happens when a turn has no tool calls. Empty finishes with the answer.
        std::function<no_tool_call_decision(no_tool_call_context const&)> on_no_tool_call;
    };

    struct [[nodiscard]] loop_result {
        // The last assistant answer (also on exhaustion).
        std::string answer;
        // Every answer and tool block, folded with the shared text rule.
        std::string transcript;
        int         turns  = 0;
        // True when max_turns was reached while the model was still calling tools.
        bool exhausted     = false;
        // The user declined a call. The answer/transcript hold the partial run.
        bool cancelled     = false;
        // Non-zero when a turn failed; `error` then carries the message.
        int         status = 0;
        std::string error;
    };

    [[nodiscard]] co_task<loop_result>
    run_turn_driver(std::string initial, loop_options options, loop_io io, turn_policy policy = {});

    // The standard chat policy: refusal retries, no-action nudging and the DONE
    // completion marker. `nudge_on_no_action` is true when the effective toolset
    // can edit files.
    [[nodiscard]] turn_policy standard_policy(bool nudge_on_no_action, int refusal_retries = 3);

    // Keep the first `head_lines` lines and at most `max_bytes` bytes, appending a
    // one-line note when anything was dropped. 0 disables either limit.
    [[nodiscard]] std::string
    truncate_tool_result(std::string_view text, std::size_t head_lines, std::size_t max_bytes);

    // Apply the budget to each `### Tool:` result separately. A batch whose first
    // result is a big read must not hide the results of the calls after it.
    [[nodiscard]] std::string
    truncate_tool_blocks(std::string_view blocks, std::size_t head_lines, std::size_t max_bytes);

} // namespace dana::agents
