#include "standard.hpp"

#include "../runtime/background.hpp"
#include "../runtime/tool_call.hpp"
#include "bridge.hpp"
#include "catalog.hpp"
#include "tool_runner.hpp"

#include <string>
#include <string_view>
#include <utility>

namespace dana::agents {

    namespace {

        // Chat providers keep a conservative turn cap because the site owns its
        // history. Native API loops are compaction-bounded.
        constexpr int kChatMaxTurns = 25;

        bool has_tool_calls(std::string_view answer) {
            return !tool_call::extract(answer).empty();
        }

    } // namespace

    // NOLINTNEXTLINE(cppcoreguidelines-avoid-reference-coroutine-parameters)
    task<agent_result> run_standard(agent_context& ctx, standard_options options) {
        auto&        config = ctx.config();
        loop_options loop   = options.loop;
        if (!config.max_turns_set) {
            loop.max_turns = ctx.transport().mode() == bridge_mode::chat ? kChatMaxTurns : 0;
        }
        loop.summarize = ctx.transport().summarizer();
        if (loop.context_tokens == 0) {
            loop.context_tokens = ctx.transport().context_tokens();
        }
        loop.tool_result_prefix =
          "Continue the task: emit the next tool call, or answer without one when done.\n"
          "Do not repeat a call whose result is already shown.\n\n";
        loop.refusal_retries = 3;
        loop.refusal_nudge =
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
        loop.nudge_on_no_action = ctx.has_edit_tools();
        loop.completion_marker  = "DONE";

        bool const native = ctx.transport().native_tools();
        // Native transports already carry the agent prompt as a system message
        // (set when the session was opened), so the first user turn is only the
        // task and its closing note. Chat transports keep the whole preamble in
        // the first message because the site owns the conversation.
        std::string const full_initial =
          native
            ? build_agent_user(ctx.chain(), ctx.tools_visible(), ctx.aliases(), true, ctx.catalog(), true, false)
            : build_agent_message(
                ctx.chain(),
                ctx.tools_visible(),
                config,
                ctx.aliases(),
                native,
                ctx.catalog(),
                true,
                true,
                options.instructions);
        bool const        resumed = ctx.transport().owns_history() && !ctx.transport().conversation().history().empty();
        bool const        catalog_changed = ctx.transport().conversation().catalog_fingerprint() != ctx.fingerprint();
        std::string const initial =
          resumed
            ? build_agent_message(
                ctx.chain(),
                ctx.tools_visible(),
                config,
                ctx.aliases(),
                native,
                ctx.catalog(),
                false,
                !native && catalog_changed,
                options.instructions)
            : full_initial;
        ctx.transport().conversation().set_catalog_fingerprint(ctx.fingerprint());

        int  turn_number       = 0;
        bool switched_model    = false;
        bool send_initial_next = false;
        bool saw_no_action     = false;

        loop_io hooks;
        hooks.turn = [&](std::string_view prompt) -> ai::turn_result {
            ++turn_number;
            if (ctx.display().turn_start) {
                ctx.display().turn_start(turn_number, loop.max_turns);
            }
            std::string_view const actual = send_initial_next ? std::string_view{initial} : prompt;
            send_initial_next             = false;
            auto result                   = ctx.transport().send(actual);
            if (ctx.display().prose) {
                ctx.display().prose(ctx.aliases().reveal(result.answer));
            }

            bool const no_action = !result.used_site_tools && !has_tool_calls(result.answer);
            if (!switched_model && !config.fallback_model.empty() &&
                (result.used_site_tools || (saw_no_action && no_action && loop.nudge_on_no_action)))
            {
                if (auto replacement = ctx.reopen(config.fallback_model)) {
                    switched_model = true;
                    ctx.set_bridge(std::move(replacement));
                    send_initial_next = true;
                    if (ctx.display().status) {
                        ctx.display().status(
                          "! the model did not use the tools; retrying with " + config.fallback_model + "\n");
                    }
                }
            }
            saw_no_action = no_action;
            return result;
        };
        hooks.after_turn = [&ctx] {
            ctx.transport().save();
        };
        hooks.tools_failed = [&ctx] {
            return ctx.tools().last_failed();
        };
        hooks.tools_cancelled = [&ctx] {
            return ctx.tools().last_cancelled();
        };
        hooks.run_tools = [&ctx](std::string_view answer) -> std::optional<std::string> {
            auto batch = ctx.tools().run_text(answer);
            if (!batch) {
                return std::nullopt;
            }
            ctx.append_text(batch->blocks);
            return std::move(batch->blocks);
        };
        hooks.run_native_tools = [&ctx](std::vector<ai::native_call> const& calls) -> std::optional<std::string> {
            auto batch = ctx.tools().run_native(calls, ctx.transport());
            if (!batch) {
                return std::nullopt;
            }
            ctx.append_text(batch->blocks);
            return std::move(batch->blocks);
        };
        hooks.status = [&ctx](std::string_view text) {
            if (ctx.display().status) {
                ctx.display().status(text);
            }
        };
        hooks.set_final_step = [&ctx](bool final) {
            if (ctx.native()) {
                ctx.transport().conversation().set_tool_choice(final ? "none" : "");
            }
        };
        hooks.pending_background = [] {
            std::string out;
            for (auto const& job : background::poll()) {
                out += R"(<background-result kind="shell" id=")";
                out += job.id;
                out += "\">\nexit ";
                out += std::to_string(job.exit_code);
                out += '\n';
                out += job.output;
                if (!out.ends_with('\n')) {
                    out += '\n';
                }
                out += "</background-result>\n";
            }
            return out;
        };

        auto const loop_result = run_loop(initial, loop, hooks);
        if (loop_result.status != 0) {
            throw agent_failure{tool_status::internal_error, loop_result.error};
        }

        agent_result result;
        result.answer     = loop_result.answer;
        result.transcript = loop_result.transcript;
        result.context    = ctx.context();
        result.turns      = loop_result.turns;
        result.exhausted  = loop_result.exhausted;
        result.cancelled  = loop_result.cancelled;
        co_return result;
    }

} // namespace dana::agents
