#include "turn_driver.hpp"

#include "../ai/compaction.hpp"
#include "../core/strings.hpp"
#include "../runtime/tool_call.hpp"

#include <algorithm>
#include <string>
#include <string_view>
#include <utility>
#include <cstdint>

namespace dana::agents {

    namespace {

        // UTF-8 continuation bytes are 10xxxxxx; the mask isolates the two high
        // bits so a byte cap can back off to a code-point boundary.
        constexpr std::uint8_t kUtf8ContinuationMask = 0xC0U;
        constexpr std::uint8_t kUtf8ContinuationBits = 0x80U;
        // Snap to a newline only when it is within the last fifth of the prefix.
        constexpr std::size_t kNewlineSnapNumerator   = 4U;
        constexpr std::size_t kNewlineSnapDenominator = 5U;

    } // namespace

    std::string truncate_tool_result(std::string_view text, std::size_t head_lines, std::size_t max_bytes) {
        std::string_view kept = text;

        if (head_lines != 0) {
            std::size_t lines = 0;
            std::size_t pos   = 0;
            while (pos < kept.size() && lines < head_lines) {
                if (kept[pos] == '\n') {
                    ++lines;
                }
                ++pos;
            }
            kept = kept.substr(0, pos);
        }

        if (max_bytes != 0 && kept.size() > max_bytes) {
            std::size_t cut = max_bytes;
            // Never split a UTF-8 sequence: a byte at the cut that is a
            // continuation byte (10xxxxxx) means the lead byte is just before
            // it, so back off until the prefix ends on a code-point boundary.
            while (
              cut > 0 && (static_cast<std::uint8_t>(kept.at(cut)) & kUtf8ContinuationMask) == kUtf8ContinuationBits)
            {
                --cut;
            }
            // Prefer a line boundary when one is close, so a truncated block
            // does not end mid-line. `head_lines` already handles the explicit
            // line cap; this only tidies the byte cap.
            auto const last_newline = kept.substr(0, cut).rfind('\n');
            if (last_newline != std::string_view::npos &&
                last_newline >= cut * kNewlineSnapNumerator / kNewlineSnapDenominator)
            {
                cut = last_newline;
            }
            kept = kept.substr(0, cut);
        }

        if (kept.size() == text.size()) {
            return std::string(text);
        }

        std::string out{kept};
        if (!out.empty() && !out.ends_with('\n')) {
            out += '\n';
        }
        out += "[truncated: ";
        out += std::to_string(text.size() - kept.size());
        out += " bytes omitted]";
        if (head_lines != 0) {
            out += " (first ";
            out += std::to_string(head_lines);
            out += " lines kept)";
        }
        out += '\n';
        return out;
    }

    std::string truncate_tool_blocks(std::string_view blocks, std::size_t head_lines, std::size_t max_bytes) {
        std::string out;
        std::size_t start = 0;
        while (start < blocks.size()) {
            // Every result begins with the `### Tool:` heading at the start of a
            // line, so the newline before the next heading ends the current block.
            auto const        next  = blocks.find("\n### Tool: ", start);
            std::size_t const end   = next == std::string_view::npos ? blocks.size() : next + 1;
            out                    += truncate_tool_result(blocks.substr(start, end - start), head_lines, max_bytes);
            start                   = end;
        }
        return out;
    }

    loop_result
    run_turn_driver(std::string initial, loop_options const& options, loop_io const& io, turn_policy const& policy) {
        loop_result       result;
        std::size_t const initial_tokens = ai::compaction::estimate_tokens(initial);
        std::string       prompt         = std::move(initial);
        std::string       last_answer;
        int               refusals = 0;
        bool              acted    = false;

        // The chat transport sends only the tool blocks Dana controls, so
        // compact those (and the final transcript) to the model's window.
        ai::compaction::budget limits;
        limits.context_tokens =
          options.context_tokens != 0 ? options.context_tokens : ai::compaction::default_context_tokens(false);
        limits.reserved_completion = options.reserved_completion;
        limits.safety_margin       = options.safety_margin;
        limits.fixed_tokens        = initial_tokens;
        ai::compaction::options compact_options;
        compact_options.focus     = options.focus;
        compact_options.summarize = options.summarize;
        auto const finish         = [&](loop_result out) {
            // The final transcript is display-only; never spend an LLM call
            // summarizing it. Only the per-turn model context uses the
            // summarizer.
            ai::compaction::options final_options = compact_options;
            final_options.summarize               = {};
            auto report                           = ai::compaction::compact_text(out.transcript, limits, final_options);
            out.transcript                        = std::move(report.text);
            return out;
        };

        for (int turn = 1; options.max_turns == 0 || turn <= options.max_turns; ++turn) {
            result.turns          = turn;
            // The last allowed step is a wrap-up: native transports disable
            // tools (`toolChoice: "none"`) and the prompt asks for a summary.
            bool const final_step = options.max_turns != 0 && turn == options.max_turns;
            if (io.set_final_step) {
                io.set_final_step(final_step);
            }
            std::string step_prompt = prompt;
            if (io.pending_background) {
                auto const background = io.pending_background();
                if (!background.empty()) {
                    step_prompt += "\n\n";
                    step_prompt += background;
                }
            }
            if (final_step && !options.max_steps_prompt.empty()) {
                step_prompt += options.max_steps_prompt;
            }

            auto answered = io.turn(step_prompt);
            if (answered.status != 0) [[unlikely]] {
                text::append_block(result.transcript, answered.answer);
                result.status = answered.status;
                result.answer = std::move(answered.answer);
                result.error  = answered.failure == ai::turn_failure::context_limit
                                  ? "the turn failed: context limit reached"
                                  : "the turn failed";
                return finish(std::move(result));
            }
            // Persist the assistant message before any tool runs. If the process
            // dies during execution, the resumed transcript records the calls as
            // issued (repaired to answered) instead of losing and re-running them.
            if (io.after_turn) {
                io.after_turn();
            }
            // Never execute calls on the wrap-up step: the model was told to
            // summarize, and the step budget is spent.
            if (final_step) {
                text::append_block(result.transcript, answered.answer);
                result.answer    = std::move(answered.answer);
                result.exhausted = true;
                return finish(std::move(result));
            }

            // Native provider calls take the same path as text calls, but the
            // results go back as structured tool messages instead of a text
            // prompt. The callback appends them to the conversation.
            if (!answered.calls.empty() && io.run_native_tools) {
                auto native_blocks = io.run_native_tools(answered.calls);
                if (!native_blocks) {
                    text::append_block(result.transcript, answered.answer);
                    result.answer = std::move(answered.answer);
                    return finish(std::move(result));
                }
                acted         = true;
                result.answer = answered.answer;
                if (options.show_tools && io.status) {
                    io.status(*native_blocks);
                }
                text::append_block(result.transcript, answered.answer);
                text::append_block(result.transcript, *native_blocks);
                if (io.tools_cancelled && io.tools_cancelled()) {
                    result.cancelled = true;
                    return finish(std::move(result));
                }
                prompt = {};
                continue;
            }

            auto blocks = io.run_tools(answered.answer);
            if (!blocks) {
                text::append_block(result.transcript, answered.answer);
                no_tool_call_context const context{
                  .answer          = answered.answer,
                  .used_site_tools = answered.used_site_tools,
                  .acted           = acted,
                  .tools_failed    = io.tools_failed && io.tools_failed(),
                  .refusals        = refusals,
                  .last_answer     = last_answer,
                };
                no_tool_call_decision decision;
                if (policy.on_no_tool_call) {
                    decision = policy.on_no_tool_call(context);
                }
                if (decision.action == no_tool_call_decision::kind::nudge) {
                    ++refusals;
                    if (io.status) {
                        io.status("! no tool call; nudging the model\n");
                    }
                    last_answer = std::move(answered.answer);
                    prompt      = std::move(decision.prompt);
                    continue;
                }
                if (decision.action == no_tool_call_decision::kind::keep_previous) {
                    result.answer = std::move(last_answer);
                    return finish(std::move(result));
                }
                result.answer = std::move(answered.answer);
                return finish(std::move(result));
            }

            acted         = true;
            result.answer = answered.answer;
            if (options.show_tools && io.status) {
                io.status(*blocks);
            }

            text::append_block(result.transcript, tool_call::replace_calls(answered.answer, *blocks));
            if (io.tools_cancelled && io.tools_cancelled()) {
                result.cancelled = true;
                return finish(std::move(result));
            }
            std::string const tool_text =
              truncate_tool_blocks(*blocks, options.tool_head_lines, options.tool_max_bytes);
            auto const compacted = ai::compaction::compact_text(tool_text, limits, compact_options);
            prompt               = options.tool_result_prefix + compacted.text;
        }

        result.exhausted = options.max_turns != 0;
        return finish(std::move(result));
    }

} // namespace dana::agents
