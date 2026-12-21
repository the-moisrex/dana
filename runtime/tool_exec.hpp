#pragma once

// The execution half of the tool-call layer: take a resolved `tool_call::call`,
// validate it against the prompt's declared input, approve it through the
// policy, and run it in-process. Every transport (native provider tool calls and
// text-extracted calls) goes through `execute_tool`, so they share validation,
// authorization, error semantics and output validation.
//
// `run_tools_in_text(view, text, options)` stays as the text-mode wrapper: it
// extracts the calls from an answer and folds the results into the compact
// `### Tool:` blocks the model reads on its next turn.

#include "basic_context.hpp"
#include "catalog_context.hpp"
#include "catalog_snapshot.hpp"
#include "permission.hpp"
#include "stage.hpp"
#include "tool_call.hpp"
#include "tool_result.hpp"

#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace dana::policy {
    class engine;
} // namespace dana::policy

namespace dana {

    // The batch-level knobs for folding an answer's calls into model-facing
    // blocks. `run_tools_in_text` and `run_tool_calls` share it.
    struct [[nodiscard]] tool_batch_options {
        // Turn policy asks into allows (never overrides a deny).
        bool yes              = false;
        // Stop at the first failed call instead of feeding the error back.
        bool abort_on_error   = false;
        // Build the machine-readable `json_report` as well as the blocks.
        bool json             = false;
        // Run at most this many calls (0 = unlimited). Excess calls are dropped
        // with a note in `blocks`, so a runaway answer cannot execute forever.
        std::size_t max_calls = 0;
        // Optional per-call gate, run after the call is extracted and before the
        // policy and the prompt. Returning false with a reason rejects the call: it
        // is reported as a failed `### Tool:` block and never runs. The agent loop
        // uses it to refuse a blind line edit to a file that was not read (or
        // changed since the read); `.tools.run` leaves it unset.
        std::function<bool(tool_call::call const&, std::string&)> guard;
        // Called once per call before the guard, policy and execution, so a
        // caller can report activity while it is happening. It never changes the
        // outcome.
        std::function<void(tool_call::call const&)> on_start;
        // Called once per call after it finishes, or when the guard rejects it.
        // Unlike `tool_batch_result::results` this fires for every call even when
        // a later call aborts the batch, so a progress entry never stays "in
        // progress".
        std::function<void(tool_call::call const&, tool_result const&)> on_result;
        // Optional agent authorization, run before policy and execution. The
        // agent decides which calls it permits; the global policy engine is the
        // second gate. Returning false with a reason rejects the call.
        std::function<bool(tool_call::call const&, std::string&)> authorize;
        // The tools advertised for this turn. A call to an advertised tool that
        // has since disappeared or changed is `unavailable`; a call to a tool that
        // was never advertised still goes through policy.
        catalog_snapshot const* snapshot                                  = nullptr;
        // The semantic permission policy. When set it replaces the command
        // policy engine as the gate: the call is an `(action, resource)` request
        // and `ask` is the transport's approval callback. Null keeps the legacy
        // command policy engine.
        permission::policy const*                       permission_policy = nullptr;
        permission::ask_fn                              ask;
        std::function<void(permission::request const&)> on_always;
        // The interactive channel for the `question` tool (see catalog_context).
        question::ask_fn ask_question;
    };

    // The result of running a batch of calls: what ran, what failed, and the
    // model-facing blocks.
    struct [[nodiscard]] tool_batch_result {
        // The calls found in the input text (empty when there were none).
        std::vector<tool_call::call> calls;
        // Names of the calls that failed, in call order. A loop uses this to
        // tell a real completion from a premature "done" after a bad edit.
        std::vector<std::string> failed_calls;

        // Per-call output, in call order, for a caller that wants to report
        // progress. `blocks` is the same data folded into the model-facing form.
        struct call_result {
            std::string    name;
            nlohmann::json input;
            std::string    output;
            int            exit_code = 0;
            bool           ok        = true;
        };

        std::vector<call_result> results;
        // The `### Tool: <name>` blocks, in call order. Empty when there were no
        // calls; a call that produced no output still contributes its block.
        std::string blocks;
        // A JSON array of {tool, input, ok, exit, output}; only when `json`.
        std::string json_report;
    };

    // The per-call knobs for `execute_tool`.
    struct [[nodiscard]] tool_execute_options {
        // Turn policy asks into allows (never overrides a deny).
        bool yes                         = false;
        // A background job was requested. Jobs are deferred, so this currently
        // yields `tool_status::unavailable`.
        bool background                  = false;
        // Validate stdout against the descriptor's `output_schema` when present.
        bool validate_output             = true;
        // Bound the model-facing content, with an explicit truncation note.
        std::size_t max_content_bytes    = std::size_t{64} * 1024;
        // The per-turn policy engine. Sharing one across a turn keeps `[a]lways`
        // and `[d]eny` answers (and the loaded policy files) alive between calls.
        // Null means `execute_tool` builds a throwaway engine for a standalone
        // caller.
        policy::engine* engine           = nullptr;
        // The tools advertised for this turn (see `tool_batch_options::snapshot`).
        catalog_snapshot const* snapshot = nullptr;
        // Agent authorization, run before policy. See
        // `tool_batch_options::authorize`.
        std::function<bool(tool_call::call const&, std::string&)> authorize;
        // Semantic permission gate. See
        // `tool_batch_options::permission_policy`.
        permission::policy const*                       permission_policy = nullptr;
        permission::ask_fn                              ask;
        std::function<void(permission::request const&)> on_always;
        // The interactive channel for the `question` tool. Empty means the tool
        // cancels instead of guessing an answer.
        question::ask_fn ask_question;
        // The caller already authorized this call (the ACP server gates before
        // dispatching). Skip the gate here instead of prompting twice.
        bool authorized = false;
    };

    // The single per-call path. `ctx` supplies catalog metadata (availability,
    // summary); `current` supplies the in-process execution environment.
    [[nodiscard]] tool_result execute_tool(
      basic_context const&        current,
      tool_call::call const&      call,
      catalog_context const&      ctx,
      tool_execute_options const& opts = {});

    // Run every call in `text`. A policy deny or a cancelled approval always
    // aborts, whatever `abort_on_error` says: that is the user saying no.
    [[nodiscard]] tool_batch_result
    run_tools_in_text(basic_context const& current, std::string_view text, tool_batch_options const& opts);

    // Run an already-extracted batch. The native transport uses this so it does
    // not re-serialize a provider's calls into text and re-parse them.
    [[nodiscard]] tool_batch_result
    run_tool_calls(basic_context const& current, std::vector<tool_call::call> calls, tool_batch_options const& opts);

} // namespace dana
