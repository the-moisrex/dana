#pragma once

// The provider-independent agentic loop behind `.ai.loop`: send the task, read
// the answer, run the tool calls it contains, feed the results back, repeat
// until the model answers without a call (or the turn budget runs out).
//
// Everything with a side effect is injected, so the loop itself is pure logic
// and unit-testable without a provider: `turn` runs one assistant turn,
// `run_tools` executes the calls in an answer (returning nullopt when there
// were none) and `status` receives the one-line progress notes for stderr.

#include "../ai/cli.hpp"

#include <cstddef>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace dana::agents {

    // todo: the word "loop" is not meaningful enough find better name for it (I though agent meant the same thing?)
    struct [[nodiscard]] loop_options {
        // Hard stop; 0 means no turn cap. The native/API loop leaves this at 0
        // and relies on compaction, while the web/chat loop sets 25. A model
        // that never stops calling tools is also bounded by the repeat-call
        // guard and the context budget.
        int max_turns = 0;

        // todo: per-turn cap is stupid. We should remove it.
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
        // How many times a turn that did not call a tool may be answered with
        // `refusal_nudge` instead of ending the loop. Web models sometimes fall
        // back to their site's own agent and refuse ("I can't access the
        // workspace") or answer with a patch instead of acting; one nudge
        // usually gets them to emit the tool call.
        int         refusal_retries = 0;
        std::string refusal_nudge;
        // Also nudge when the answer contains a fenced code block, or when no
        // tool has run at all yet. A planner that replies with a patch, a
        // report, or "I can't access the files" (in any language) has not done
        // the task; this catches refusals the keyword check misses.
        // todo: this is an stupid design flaw. The chat agents should handle this nudging; no need for this option, I think!
        bool nudge_on_no_action = false;
        // If a nudged turn answers with exactly this word, the previous answer
        // was already a finished result: keep it and stop instead of replacing
        // it with the marker.
        // todo: we should remove this; any non-tool-calling respond should be considered as completion, we don't need a marker.
        std::string completion_marker;
        // Context compaction (Phase 7). `context_tokens` is the model window
        // (0 = the provider/mode default). The loop keeps the chat tool blocks
        // inside this budget and compacts the final transcript.
        std::size_t              context_tokens      = 0;
        std::size_t              reserved_completion = 4096;
        std::size_t              safety_margin       = 1024;
        std::vector<std::string> focus; // todo: WTF is this?
        // Optional LLM summarizer used by compaction when the context window is
        // running out. Empty means the deterministic drop/compress/truncate
        // cascade only.
        // todo: why do we need this here?
        std::function<std::string(std::string_view)> summarize;
        // Appended to the prompt of the final allowed step. Native transports
        // also set `toolChoice: "none"`, so the model summarizes instead of
        // calling another tool.
        std::string max_steps_prompt =
          "\n\nYou have reached the step limit. Do not call any more tools. Summarize what you did and what "
          "remains, and finish with a plain answer.\n";
    };

    struct [[nodiscard]] loop_io {
        // todo: do we need all of these to be std::function? Can they be std::function_ref?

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

    loop_result run_loop(std::string initial, loop_options const& options, loop_io const& io);

    // Keep the first `head_lines` lines and at most `max_bytes` bytes, appending a
    // one-line note when anything was dropped. 0 disables either limit.
    [[nodiscard]] std::string
    truncate_tool_result(std::string_view text, std::size_t head_lines, std::size_t max_bytes);

    // Apply the budget to each `### Tool:` result separately. A batch whose first
    // result is a big read must not hide the results of the calls after it.
    [[nodiscard]] std::string
    truncate_tool_blocks(std::string_view blocks, std::size_t head_lines, std::size_t max_bytes);

} // namespace dana::agents
