#include "loop.hpp"

#include "../core/strings.hpp"
#include "../runtime/background.hpp"
#include "../runtime/catalog_snapshot.hpp"
#include "../runtime/errors.hpp"
#include "../runtime/facts.hpp"
#include "../runtime/tool_call.hpp"
#include "bridge.hpp"
#include "context_policy.hpp"
#include "prompt_builder.hpp"
#include "tool_batch_runner.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include <cstdint>

namespace dana::agents {

    namespace {

        // Chat providers keep a conservative turn cap because the site owns its
        // history. Native API loops are compaction-bounded.
        constexpr int kChatMaxTurns = 25;

        bool has_tool_calls(std::string_view answer) {
            return !tool_call::extract(answer).empty();
        }

        // A web model sometimes falls back to its site's own agent and refuses
        // ("I can't access the workspace", "the tools aren't connected"). Detect
        // that so the policy can nudge it instead of ending on the refusal.
        bool looks_like_refusal(std::string_view answer) {
            // Models often write the apostrophe as U+2019 ("can’t", "wasn’t"),
            // so fold the typographic forms to ASCII before matching.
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
              "aren't able"};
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
              "task"};
            auto const has = [&lower](auto const& needles) {
                return std::ranges::any_of(needles, [&lower](std::string_view needle) {
                    return lower.contains(needle);
                });
            };
            return has(negations) && has(subjects);
        }

        // A fenced block in a no-call answer is a patch or a report, not a tool
        // call (the tool-call extractor already consumed any valid call).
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

        std::string pending_background() {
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
        }

        void append_recent_tool_blocks(std::string& recent, std::string_view blocks) {
            constexpr std::size_t kMaxRecentBytes = std::size_t{128} * 1024;
            if (!recent.empty() && !recent.ends_with('\n')) {
                recent += '\n';
            }
            recent.append(blocks);
            if (recent.size() > kMaxRecentBytes) {
                recent.erase(0, recent.size() - kMaxRecentBytes);
            }
        }

    } // namespace

    turn_policy standard_turn_policy(bool const nudge_on_no_action, int const refusal_retries) {
        turn_policy policy;
        policy.on_no_tool_call = [nudge_on_no_action, refusal_retries](no_tool_call_context const& ctx) {
            bool const marker = text::trim(text::strip_newlines(ctx.answer)) == "DONE";
            bool const failed = ctx.tools_failed;
            // A nudge can also confirm that the previous answer was the
            // finished result; keep that answer instead of the marker. Only
            // trust it when a tool actually ran, the site did not take over
            // the turn, and the last call did not fail.
            if (marker && ctx.acted && !ctx.used_site_tools && ctx.refusals > 0 && !failed) {
                return no_tool_call_decision{.action = no_tool_call_decision::kind::keep_previous, .prompt = {}};
            }
            // A web model can fall back to its site's own agent, refuse, or
            // reply with a patch instead of calling a tool. Nudge it before
            // accepting that as the answer.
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
            // The marker without any tool call is not a finished result; keep
            // the substantive answer we were nudging away from.
            if (marker && !ctx.acted && !ctx.last_answer.empty()) {
                return no_tool_call_decision{.action = no_tool_call_decision::kind::keep_previous, .prompt = {}};
            }
            return no_tool_call_decision{.action = no_tool_call_decision::kind::finish, .prompt = {}};
        };
        return policy;
    }

    agent_result run_agent_loop(agent_request& request, loop_spec spec) {
        auto const& config  = request.config;
        bool const  native  = request.provider != nullptr && request.provider->native_tools;
        view const& chain   = *request.chain;
        auto const& aliases = *request.aliases;

        view agent_view    = chain;
        agent_view.granted = chain.granted & spec.granted;
        if (config.read_only) {
            agent_view.granted &= ~(access::write | access::executable);
        }
        toolset tools = effective_toolset(spec.tools, config);
        tools.set_access(tools.access_of() & agent_view.granted);
        std::string const  catalog      = native ? std::string{} : build_chat_catalog(agent_view, tools, config);
        std::string const  fingerprint  = catalog_fingerprint(catalog);
        std::string const& instructions = spec.instructions;

        if (config.print_prompt) {
            if (request.rendered_prompt != nullptr) {
                // A single-turn agent (plain) sends the raw chain context, so
                // that is the prompt to show; the agent wrapper is never sent.
                *request.rendered_prompt =
                  spec.single_turn
                    ? std::string(request.input)
                    : build_agent_message(
                        agent_view,
                        tools,
                        config,
                        aliases,
                        native,
                        catalog,
                        true,
                        !native,
                        instructions);
            }
            return {};
        }

        if (spec.single_turn) {
            auto transport = request.open_transport({}, {}, false);
            if (transport == nullptr) [[unlikely]] {
                throw agent_failure{tool_status::internal_error, "agent: no provider bridge is open\n"};
            }
            auto const result = transport->operations().send(request.input, {});
            transport->operations().save();
            if (result.status != 0) {
                throw agent_failure{tool_status::internal_error, "the turn failed"};
            }
            agent_result out;
            out.answer  = result.answer;
            out.context = result.answer;
            out.turns   = 1;
            return out;
        }

        std::vector<nlohmann::json> const native_defs = build_native_tools(agent_view, tools, config);
        std::string const                 system =
          native ? build_agent_system(agent_view, tools, config, aliases, native, instructions) : "";
        std::string const full_initial =
          native ? build_agent_user(agent_view, tools, aliases, native, catalog, true, false)
                 : build_agent_message(agent_view, tools, config, aliases, native, catalog, true, true, instructions);

        transport_spec tspec;
        tspec.catalog_fingerprint = fingerprint;
        if (native) {
            tspec.tools         = native_defs;
            tspec.system_prompt = system;
        }

        auto transport = request.open_transport({}, tspec, false);
        if (transport == nullptr) {
            throw agent_failure{tool_status::internal_error, "agent: no provider bridge is open\n"};
        }
        agent_view.api_mode = transport->mode() == bridge_mode::api;

        catalog_snapshot snapshot;
        snapshot.entries.reserve(native_defs.size());
        for (auto const& tool : native_defs) {
            auto const& fn = tool.at("function");
            snapshot.entries.push_back({
              .name        = fn.at("name").get<std::string>(),
              .fingerprint = fn.at("parameters").dump(),
            });
        }

        resolved_permission resolved = compose_gate(spec.permission, request.transport, agent_view);
        tool_batch_runner   runner(agent_view, aliases, config, request.display, std::move(resolved), &snapshot, tools);

        bool const        resumed         = transport->owns_history() && !transport->conversation().history().empty();
        bool const        catalog_changed = transport->conversation().catalog_fingerprint() != fingerprint;
        std::string const initial =
          resumed
            ? build_resume_message(agent_view, tools, config, aliases, native, catalog, catalog_changed, instructions)
            : full_initial;
        transport->conversation().set_catalog_fingerprint(fingerprint);

        loop_options loop = config.loop;
        if (!config.max_turns_set) {
            loop.max_turns = transport->mode() == bridge_mode::chat ? kChatMaxTurns : 0;
        }
        loop.summarize =
          native ? make_api_summarizer(transport->session()) : std::function<std::string(std::string_view)>{};
        if (loop.context_tokens == 0) {
            loop.context_tokens = transport->context_tokens();
        }
        loop.tool_result_prefix =
          "Continue the task: emit the next tool call, or answer without one when done.\n"
          "Do not repeat a call whose result is already shown.\n\n";

        bool const          chat_mode = transport->mode() == bridge_mode::chat;
        chat_context_policy chat_policy(loop.context_tokens, loop.reserved_completion, loop.safety_margin);

        std::string const chat_setup =
          chat_mode ? build_agent_system(agent_view, tools, config, aliases, native, instructions) + "\n" + catalog
                    : std::string{};
        std::string original_task = std::string(request.input);
        std::string last_answer;
        std::string recent_tool_blocks;
        std::string pending_handoff_prompt;
        std::string active_model;

        auto open_fresh_chat = [&](std::string_view next_step) -> bool {
            if (!chat_policy.can_handoff()) {
                return false;
            }
            auto replacement = request.open_transport(active_model, tspec, true);
            if (replacement == nullptr) {
                return false;
            }
            chat_policy.note_handoff();
            transport = std::move(replacement);
            transport->conversation().set_catalog_fingerprint(fingerprint);
            loop.summarize =
              native ? make_api_summarizer(transport->session()) : std::function<std::string(std::string_view)>{};
            pending_handoff_prompt = build_chat_handoff({
              .setup              = chat_setup,
              .original_task      = original_task,
              .last_answer        = last_answer,
              .recent_tool_blocks = recent_tool_blocks,
              .next_step          = next_step,
              .max_bytes          = chat_policy.handoff_max_bytes(),
            });
            last_answer.clear();
            recent_tool_blocks.clear();
            return true;
        };

        std::string const fallback = spec.fallback_model.empty() ? config.fallback_model : spec.fallback_model;

        int  turn_number       = 0;
        bool switched_model    = false;
        bool send_initial_next = false;
        bool saw_no_action     = false;

        loop_io io;
        io.turn = [&](std::string_view prompt) -> ai::turn_result {
            ++turn_number;
            if (request.display.turn_start) {
                request.display.turn_start(turn_number, loop.max_turns);
            }
            std::string      actual_storage;
            std::string_view actual = send_initial_next ? std::string_view{initial} : prompt;
            send_initial_next       = false;

            if (chat_mode && !pending_handoff_prompt.empty()) {
                actual_storage = std::move(pending_handoff_prompt);
                pending_handoff_prompt.clear();
                actual = actual_storage;
            } else if (
              chat_mode && chat_policy.proactive_needed(transport->conversation(), actual) && open_fresh_chat(actual))
            {
                if (request.display.status) {
                    request.display.status("! chat context full; continuing in a fresh chat\n");
                }
                actual_storage = std::move(pending_handoff_prompt);
                pending_handoff_prompt.clear();
                actual = actual_storage;
            }

            int const         turns_before   = transport->conversation().turns();
            std::size_t const history_before = transport->conversation().history().size();
            auto              result         = transport->operations().send(actual, loop.summarize);
            if (chat_mode && result.status != 0 && result.failure == ai::turn_failure::context_limit &&
                result.answer.empty() && result.calls.empty() && transport->conversation().turns() == turns_before &&
                transport->conversation().history().size() == history_before && open_fresh_chat(actual))
            {
                if (request.display.status) {
                    request.display.status("! chat context limit reached; continuing in a fresh chat\n");
                }
                actual_storage = std::move(pending_handoff_prompt);
                pending_handoff_prompt.clear();
                actual = actual_storage;
                result = transport->operations().send(actual, loop.summarize);
            }
            if (request.display.prose) {
                request.display.prose(aliases.reveal(result.answer));
            }
            if (result.status == 0) {
                last_answer = result.answer;
            }

            bool const no_action = !result.used_site_tools && !has_tool_calls(result.answer);
            if (!switched_model && !fallback.empty() &&
                (result.used_site_tools || (saw_no_action && no_action && tools.can_edit())))
            {
                if (auto replacement = request.open_transport(fallback, tspec, false)) {
                    switched_model = true;
                    active_model   = fallback;
                    transport      = std::move(replacement);
                    transport->conversation().set_catalog_fingerprint(fingerprint);
                    loop.summarize    = native ? make_api_summarizer(transport->session())
                                               : std::function<std::string(std::string_view)>{};
                    send_initial_next = true;
                    if (request.display.status) {
                        request.display.status("! the model did not use the tools; retrying with " + fallback + "\n");
                    }
                }
            }
            saw_no_action = no_action;
            return result;
        };
        io.after_turn = [&] {
            transport->operations().save();
        };
        io.tools_failed = [&] {
            return runner.last_failed();
        };
        io.tools_cancelled = [&] {
            return runner.last_cancelled();
        };
        io.run_tools = [&](std::string_view answer) -> std::optional<std::string> {
            auto batch = runner.run_text(answer);
            if (!batch) {
                return std::nullopt;
            }
            append_recent_tool_blocks(recent_tool_blocks, batch->blocks);
            if (request.session != nullptr) {
                request.session->append_text(batch->blocks);
            }
            return std::move(batch->blocks);
        };
        io.run_native_tools = [&](std::vector<ai::native_call> const& calls) -> std::optional<std::string> {
            auto batch = runner.run_native(calls, transport->operations());
            if (!batch) {
                return std::nullopt;
            }
            append_recent_tool_blocks(recent_tool_blocks, batch->blocks);
            if (request.session != nullptr) {
                request.session->append_text(batch->blocks);
            }
            return std::move(batch->blocks);
        };
        io.status = [&](std::string_view text) {
            if (request.display.status) {
                request.display.status(text);
            }
        };
        io.set_final_step = [&](bool final) {
            if (native) {
                transport->conversation().set_tool_choice(final ? "none" : "");
            }
        };
        io.pending_background = [] {
            return pending_background();
        };

        turn_policy policy = spec.policy;
        if (!policy.on_no_tool_call) {
            policy = standard_turn_policy(tools.can_edit());
        }
        auto const loop_result = run_turn_driver(initial, loop, io, policy);
        transport->operations().save();
        if (loop_result.status != 0) {
            throw agent_failure{tool_status::internal_error, loop_result.error};
        }

        agent_result result;
        result.answer     = loop_result.answer;
        result.transcript = loop_result.transcript;
        result.context    = request.session != nullptr ? request.session->context() : std::string{};
        result.turns      = loop_result.turns;
        result.exhausted  = loop_result.exhausted;
        result.cancelled  = loop_result.cancelled;
        return result;
    }

} // namespace dana::agents
