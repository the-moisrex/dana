#include "turn_driver.hpp"

#include "../ai/compaction.hpp"
#include "../core/strings.hpp"
#include "../runtime/tool_call.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>

namespace dana::agents {

    namespace {

        // UTF-8 continuation bytes are 10xxxxxx; the mask isolates the two high
        // bits so a byte cap can back off to a code-point boundary.
        constexpr std::uint8_t kUtf8ContinuationMask  = 0xC0U;
        constexpr std::uint8_t kUtf8ContinuationBits  = 0x80U;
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

    namespace {

        // A web model sometimes falls back to its site's own agent and refuses
        // ("I can't access the workspace", "the tools aren't connected"). Detect
        // that so the policy can nudge it instead of ending on the refusal.
        bool looks_like_refusal(std::string_view answer) {
            std::string lower;
            lower.reserve(answer.size());
            for (std::size_t i = 0; i < answer.size();) {
                if (answer.substr(i, 3) == "\xE2\x80\x99" || answer.substr(i, 3) == "\xE2\x80\x98" ||
                    answer.substr(i, 3) == "\xE2\x80\xB2")
                {
                    lower.push_back('\'');
                    i += 3;
                    continue;
                }
                if (answer.substr(i, 2) == "\xC2\xB4") {
                    lower.push_back('\'');
                    i += 2;
                    continue;
                }
                char const character = answer[i++];
                lower.push_back(static_cast<char>(std::tolower(static_cast<std::uint8_t>(character))));
            }
            constexpr std::array<std::string_view, 14> negations{
              "can't",
              "cannot",
              "couldn't",
              "could not",
              "unable",
              "not able",
              "don't have",
              "do not have",
              "not available",
              "not connected",
              "wasn't able",
              "weren't able",
              "isn't able",
              "aren't able",
            };
            constexpr std::array<std::string_view, 10> subjects{
              "tool",
              "terminal",
              "workspace",
              "access",
              "connected",
              "repository",
              "file",
              "change",
              "edit",
              "task",
            };
            auto const has = [&lower](auto const& needles) {
                return std::ranges::any_of(needles, [&lower](std::string_view needle) {
                    return lower.contains(needle);
                });
            };
            return has(negations) && has(subjects);
        }

        bool contains_fenced_block(std::string_view answer) {
            return answer.contains("```");
        }

        constexpr std::string_view kRefusalNudge =
          "STOP. Do not use any built-in or site-side Python sandbox, `code-run`,\n"
          "`canvas`, file upload, or other built-in tool. They run on a different\n"
          "machine and cannot see this workspace; using them is the bug. You are the\n"
          "planner of an external coding harness. The file content in the previous\n"
          "message is only a reference snapshot; the real file is on disk and the\n"
          "harness will run your call against it. Emit exactly one fenced ```json\n"
          "tool call now, using the tools from the first message, for example\n"
          "```json\n"
          "{\"tool\": \"edit\", \"input\": {\"path\": \"path/to/file\", \"old\": \"exact text\", \"new\": "
          "\"replacement\"}}\n"
          "```\n"
          "Do not explain, do not paste a patch, and do not reply DONE until a tool has\n"
          "actually run. If the task is already complete, reply with exactly: DONE\n";

    } // namespace

    turn_policy standard_policy(bool const nudge_on_no_action, int const refusal_retries) {
        turn_policy policy;
        policy.on_no_tool_call = [nudge_on_no_action, refusal_retries](no_tool_call_context const& ctx) {
            bool const marker = text::trim(text::strip_newlines(ctx.answer)) == "DONE";
            bool const failed = ctx.tools_failed;
            if (marker && ctx.acted && !ctx.used_site_tools && ctx.refusals > 0 && !failed) {
                return no_tool_call_decision{.action = no_tool_call_decision::kind::keep_previous, .prompt = {}};
            }
            bool const retryable =
              failed || ctx.used_site_tools || looks_like_refusal(ctx.answer) ||
              (nudge_on_no_action && contains_fenced_block(ctx.answer)) || (nudge_on_no_action && !ctx.acted) ||
              (marker && !ctx.acted);
            if (ctx.refusals < refusal_retries && retryable) {
                std::string prompt{kRefusalNudge};
                if (failed) {
                    prompt +=
                      "\nThe last tool call failed. Read its error, correct the input, and emit a new "
                      "call; do not reply DONE. If an `edit` failed with \"Could not find oldString\", "
                      "the file changed since your snapshot: call `read` on it again before editing.\n";
                }
                return no_tool_call_decision{
                  .action = no_tool_call_decision::kind::nudge,
                  .prompt = std::move(prompt),
                };
            }
            if (marker && !ctx.acted && !ctx.last_answer.empty()) {
                return no_tool_call_decision{.action = no_tool_call_decision::kind::keep_previous, .prompt = {}};
            }
            return no_tool_call_decision{.action = no_tool_call_decision::kind::finish, .prompt = {}};
        };
        return policy;
    }

    co_task<loop_result> run_turn_driver(std::string initial, loop_options options, loop_io io, turn_policy policy) {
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
                co_return finish(std::move(result));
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
                co_return finish(std::move(result));
            }

            // Native provider calls take the same path as text calls, but the
            // results go back as structured tool messages instead of a text
            // prompt. The callback appends them to the conversation.
            if (!answered.calls.empty() && io.run_native_tools) {
                auto native_blocks = io.run_native_tools(answered.calls);
                if (!native_blocks) {
                    text::append_block(result.transcript, answered.answer);
                    result.answer = std::move(answered.answer);
                    co_return finish(std::move(result));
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
                    co_return finish(std::move(result));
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
                    co_return finish(std::move(result));
                }
                result.answer = std::move(answered.answer);
                co_return finish(std::move(result));
            }

            acted         = true;
            result.answer = answered.answer;
            if (options.show_tools && io.status) {
                io.status(*blocks);
            }

            text::append_block(result.transcript, tool_call::replace_calls(answered.answer, *blocks));
            if (io.tools_cancelled && io.tools_cancelled()) {
                result.cancelled = true;
                co_return finish(std::move(result));
            }
            std::string const tool_text =
              truncate_tool_blocks(*blocks, options.tool_head_lines, options.tool_max_bytes);
            auto const compacted = ai::compaction::compact_text(tool_text, limits, compact_options);
            prompt               = options.tool_result_prefix + compacted.text;
        }

        result.exhausted = options.max_turns != 0;
        co_return finish(std::move(result));
    }

} // namespace dana::agents
