#include "agent_context.hpp"

#include "../ai/providers/registry.hpp"
#include "../core/state.hpp"
#include "../core/strings.hpp"
#include "../mcp/mcp_client.hpp"
#include "../runtime/background.hpp"
#include "../runtime/basic_context.hpp"
#include "../runtime/errors.hpp"
#include "../runtime/facts.hpp"
#include "../runtime/tool_call.hpp"
#include "prompt_builder.hpp"
#include "tool_batch.hpp"

#include <algorithm>
#include <utility>

namespace dana::agents {

    namespace {

        // Chat providers keep a conservative turn cap because the site owns its
        // history. Native API loops are compaction-bounded.
        constexpr int kChatMaxTurns = 25;

        bool has_tool_calls(std::string_view answer) {
            return !tool_call::extract(answer).empty();
        }

        std::string collect_pending_background() {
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

    } // namespace

    agent_context::agent_context(agent_flags flags)
      : ctx_(context.ptr()),
        flags_(std::move(flags)),
        agent_view_(context.derive(access::all, false)) {}

    bool agent_context::prepare() {
        dynamic_scope const scope{*ctx_};
        if (flags_.provider.empty()) {
            throw usage_error{"ai.agent: no provider given and no chat found; name one, e.g. `.ai.gap.build`\n"};
        }
        provider_ = flags_.provider;
        aliases_  = flags_.real_paths ? alias::table{} : alias::for_environment(context.env());

        std::vector<std::string> forward = flags_.forward;
        text::string_views const forward_views(forward);
        setup_ = ai::prepare_sink(provider_, forward_views);
        model_ = setup_.options.model.empty() ? setup_.instance->info().default_model : setup_.options.model;
        if (setup_.options.list) {
            context.set_output(ai::list_models_text(*setup_.instance, setup_.options));
            return false;
        }
        if (setup_.options.print_session) {
            context.set_output(ai::session_report_text(*setup_.instance, setup_.options));
            return false;
        }
        chain_scope* const chain = context.scope();
        if (chain != nullptr) {
            if (chain->yes) {
                flags_.yes = true;
            }
            if (chain->active_agent.empty()) {
                chain->active_agent = flags_.agent;
            }
            if (chain->published_agent != flags_.agent) {
                chain->published_agent = flags_.agent;
                chain->emit_progress(agent_selected_event{flags_.agent});
            }
        }
        provider_info_ = &setup_.instance->info();

        if (flags_.mcp) {
            mcp::connect_report report;
            std::string         error;
            if (!mcp::connect_servers(context.env().git_root, flags_.mcp_servers, report, error)) {
                throw soft_error{"ai.agent: " + error + "\n"};
            }
        }

        if (!flags_.print_prompt) {
            if (auto const flag = context.prior().get(fact_keys::no_changes); flag && !flag->empty()) {
                throw soft_error{std::string(context.name()) + ": no changes to verify; nothing to send\n"};
            }
            if (text::strip_newlines(context.text()).empty()) {
                throw soft_error{"ai.agent: no chain context to send\n"};
            }
        }

        json_     = setup_.options.json;
        no_color_ = setup_.options.no_color;
        raw_      = setup_.options.raw;
        ui_       = make_agent_ui(no_color_, json_, raw_, flags_.no_tools);

        transport_policy_.ask =
          chain != nullptr && chain->permission_ask ? chain->permission_ask : permission::ask_fn{&permission::tty_ask};
        transport_policy_.ask_question =
          chain != nullptr && chain->question_ask ? chain->question_ask : question::ask_fn{&question::tty_ask};
        if (chain != nullptr && chain->on_always) {
            transport_policy_.on_always = chain->on_always;
        } else {
            auto const project          = context.env().working_dir.string();
            transport_policy_.on_always = [project](permission::request const& request) {
                std::string error;
                for (auto const& resource : request.save) {
                    (void) state::permission_save(project, request.action, resource, error);
                }
            };
        }
        return true;
    }

    agent_context::~agent_context() = default;

    void agent_context::set_tools(toolset base_tools, access const granted_mask) {
        native_ = provider_info_ != nullptr && provider_info_->native_tools;
        access granted{};
        {
            dynamic_scope const scope{*ctx_};
            granted = context.granted() & granted_mask;
        }
        if (flags_.read_only) {
            granted &= ~(access::write | access::executable);
        }
        agent_view_.set_granted(granted);
        tools_ = effective_toolset(std::move(base_tools), flags_.read_only, flags_.tools);
        tools_.set_access(tools_.access_of() & granted);
        if (native_) {
            catalog_.clear();
        } else {
            dynamic_scope const scope{agent_view_};
            catalog_ = build_chat_catalog(tools_, flags_.tools);
        }
        fingerprint_ = catalog_fingerprint(catalog_);
    }

    void agent_context::set_instructions(std::string instructions) {
        instructions_ = std::move(instructions);
    }

    bool agent_context::print_prompt(bool const single_turn) {
        if (!flags_.print_prompt) {
            return false;
        }
        dynamic_scope const scope{*ctx_};
        if (single_turn) {
            context.set_output(context.text());
        } else {
            std::string message;
            {
                dynamic_scope const view_scope{agent_view_};
                message = build_agent_message(
                  tools_,
                  aliases_,
                  native_,
                  catalog_,
                  true,
                  !native_,
                  instructions_,
                  model_,
                  flags_.agents);
            }
            context.set_output(message);
        }
        context.set_diagnostic(aliases_.describe());
        return true;
    }

    std::unique_ptr<opened_transport> agent_context::open_transport(
      std::string_view const model_override,
      transport_spec const&  spec,
      bool const             fresh_chat) {
        try {
            std::vector<std::string> args;
            if (model_override.empty()) {
                args.reserve(flags_.forward.size());
                for (auto const& arg : flags_.forward) {
                    args.emplace_back(arg);
                }
            } else {
                for (std::size_t index = 0; index < flags_.forward.size(); ++index) {
                    std::string_view const arg = flags_.forward[index];
                    if (arg == "-m" || arg == "--model") {
                        ++index;
                        continue;
                    }
                    if (arg.starts_with("--model=")) {
                        continue;
                    }
                    args.emplace_back(arg);
                }
                args.emplace_back("-m");
                args.emplace_back(model_override);
            }
            text::string_views const views(args);
            auto                     prepared = ai::prepare_sink(provider_, views);
            if (fresh_chat) {
                prepared.options.new_      = true;
                prepared.options.continue_ = false;
                prepared.options.reply     = false;
            }
            if (!spec.tools.empty()) {
                prepared.tools = spec.tools;
            }
            if (!spec.system_prompt.empty()) {
                if (!prepared.options.system.empty()) {
                    prepared.options.system_parts.push_back(prepared.options.system);
                    prepared.options.system.clear();
                }
                prepared.options.system_parts.push_back(spec.system_prompt);
            }
            prepared.options.context_tokens      = flags_.context_tokens;
            prepared.options.reserved_completion = flags_.reserved_completion;
            prepared.options.focus               = flags_.focus;
            auto                     session     = ai::open_sink_session(std::move(prepared));
            chain_scope const* const chain       = ctx_ != nullptr ? ctx_->scope() : nullptr;
            if (chain != nullptr) {
                chain->emit_progress(model_event{.provider = provider_, .model = std::string(session.chat->model())});
            }
            bridge_io wiring;
            wiring.out = [this](std::string_view chunk) {
                if (json_) {
                    context.emit(out_event{chunk});
                }
            };
            wiring.err = [this](std::string_view chunk) {
                ui_.handle_stderr(chunk);
            };
            wiring.on_event = [chain](ai::stream_event const& event) {
                if (chain == nullptr) {
                    return;
                }
                if (event.kind == ai::event_kind::thinking) {
                    chain->emit_progress(thinking_event{event.text});
                } else if (event.kind == ai::event_kind::usage) {
                    chain->emit_progress(usage_event{event.data});
                }
            };
            return make_transport(std::move(session), std::move(wiring));
        } catch (std::exception const&) {
            if (!model_override.empty()) {
                return nullptr;
            }
            throw;
        }
    }

    void agent_context::start() {
        dynamic_scope const scope{*ctx_};
        {
            dynamic_scope const view_scope{agent_view_};
            native_defs_ = build_native_tools(tools_, flags_.tools);
            system_      = native_ ? build_agent_system(tools_, aliases_, native_, instructions_, model_, flags_.agents)
                                   : std::string{};
            full_initial_ =
              native_
                ? build_agent_user(tools_, aliases_, native_, catalog_, true, false)
                : build_agent_message(
                    tools_,
                    aliases_,
                    native_,
                    catalog_,
                    true,
                    true,
                    instructions_,
                    model_,
                    flags_.agents);
        }

        tspec_.catalog_fingerprint = fingerprint_;
        if (native_) {
            tspec_.tools         = native_defs_;
            tspec_.system_prompt = system_;
        }

        transport_ = open_transport({}, tspec_, false);
        if (transport_ == nullptr) {
            throw soft_error{"ai.agent: agent: no provider bridge is open\n\n",
                             std::string(context.out()),
                             context.no_clipboard(),
                             context.input().piped()};
        }
        agent_view_.set_api_mode(transport_->mode() == bridge_mode::api);

        snapshot_.entries.reserve(native_defs_.size());
        for (auto const& tool : native_defs_) {
            auto const& fn = tool.at("function");
            snapshot_.entries.push_back({
              .name        = fn.at("name").get<std::string>(),
              .fingerprint = fn.at("parameters").dump(),
            });
        }

        bool const resumed         = transport_->owns_history() && !transport_->conversation().history().empty();
        bool const catalog_changed = transport_->conversation().catalog_fingerprint() != fingerprint_;
        if (resumed) {
            dynamic_scope const view_scope{agent_view_};
            initial_ = build_resume_message(
              tools_,
              aliases_,
              native_,
              catalog_,
              catalog_changed,
              instructions_,
              model_,
              flags_.agents);
        } else {
            initial_ = full_initial_;
        }
        transport_->conversation().set_catalog_fingerprint(fingerprint_);

        chat_mode_ = transport_->mode() == bridge_mode::chat;
        loop_      = make_loop_options();
        loop_.summarize =
          native_ ? make_api_summarizer(transport_->session()) : std::function<std::string(std::string_view)>{};
        if (loop_.context_tokens == 0) {
            loop_.context_tokens = transport_->context_tokens();
        }
        loop_.tool_result_prefix =
          "Continue the task: emit the next tool call, or answer without one when done.\n"
          "Do not repeat a call whose result is already shown.\n\n";

        chat_policy_ = chat_context_policy(loop_.context_tokens, loop_.reserved_completion, loop_.safety_margin);
        if (chat_mode_) {
            dynamic_scope const view_scope{agent_view_};
            chat_setup_ =
              build_agent_system(tools_, aliases_, native_, instructions_, model_, flags_.agents) + "\n" + catalog_;
        } else {
            chat_setup_.clear();
        }
        original_task_ = std::string(context.text());
        fallback_      = flags_.fallback_model;

        limits_.context_tokens =
          loop_.context_tokens != 0 ? loop_.context_tokens : ai::compaction::default_context_tokens(false);
        limits_.reserved_completion = loop_.reserved_completion;
        limits_.safety_margin       = loop_.safety_margin;
        limits_.fixed_tokens        = ai::compaction::estimate_tokens(initial_);
        compact_options_.focus      = loop_.focus;
        compact_options_.summarize  = loop_.summarize;
        policy_                     = standard_policy(tools_.can_edit());

        dynamic_scope const view_scope{agent_view_};
        auto                resolved = compose_gate(permission_gate{}, transport_policy_);
        runner_ = std::make_unique<tool_batch_state>(aliases_, flags_, ui_, std::move(resolved), &snapshot_, tools_);
    }

    void agent_context::run_single_turn() {
        dynamic_scope const scope{*ctx_};
        auto                transport = open_transport({}, {}, false);
        if (transport == nullptr) {
            throw soft_error{"ai.agent: agent: no provider bridge is open\n\n",
                             std::string(context.out()),
                             context.no_clipboard(),
                             context.input().piped()};
        }
        auto const result = transport->operations().send(context.text(), {});
        transport->operations().save();
        if (result.status != 0) {
            throw soft_error{"ai.agent: the turn failed\n",
                             std::string(context.out()),
                             context.no_clipboard(),
                             context.input().piped()};
        }
        std::string const answer = flags_.transcript ? std::string{} : aliases_.reveal(result.answer);
        context.set_output(answer);
        context.published().set(fact_keys::ai_provider, provider_);
        context.published().set(fact_keys::agent, flags_.agent);
        if (!aliases_.empty()) {
            context.published().set(fact_keys::path_alias, alias::encode(aliases_));
        }
        if (!answer.empty()) {
            context.published().set(fact_keys::ai_answer, answer);
        }
    }

    bool agent_context::open_fresh_chat(std::string_view const next_step) {
        if (!chat_policy_.can_handoff()) {
            return false;
        }
        auto replacement = open_transport(active_model_, tspec_, true);
        if (replacement == nullptr) {
            return false;
        }
        chat_policy_.note_handoff();
        transport_ = std::move(replacement);
        transport_->conversation().set_catalog_fingerprint(fingerprint_);
        loop_.summarize =
          native_ ? make_api_summarizer(transport_->session()) : std::function<std::string(std::string_view)>{};
        pending_handoff_prompt_ = build_chat_handoff({
          .setup              = chat_setup_,
          .original_task      = original_task_,
          .last_answer        = last_answer_,
          .recent_tool_blocks = recent_tool_blocks_,
          .next_step          = next_step,
          .max_bytes          = chat_policy_.handoff_max_bytes(),
        });
        last_answer_.clear();
        recent_tool_blocks_.clear();
        return true;
    }

    ai::turn_result agent_context::turn(std::string_view const prompt) {
        ++turn_number_;
        ui_.turn_start(turn_number_, loop_.max_turns);
        std::string      actual_storage;
        std::string_view actual = send_initial_next_ ? std::string_view{initial_} : prompt;
        send_initial_next_      = false;

        if (chat_mode_ && !pending_handoff_prompt_.empty()) {
            actual_storage = std::move(pending_handoff_prompt_);
            pending_handoff_prompt_.clear();
            actual = actual_storage;
        } else if (
          chat_mode_ && chat_policy_.proactive_needed(transport_->conversation(), actual) && open_fresh_chat(actual))
        {
            ui_.status("! chat context full; continuing in a fresh chat\n");
            actual_storage = std::move(pending_handoff_prompt_);
            pending_handoff_prompt_.clear();
            actual = actual_storage;
        }

        int const         turns_before   = transport_->conversation().turns();
        std::size_t const history_before = transport_->conversation().history().size();
        auto              result         = transport_->operations().send(actual, loop_.summarize);
        if (chat_mode_ && result.status != 0 && result.failure == ai::turn_failure::context_limit &&
            result.answer.empty() && result.calls.empty() && transport_->conversation().turns() == turns_before &&
            transport_->conversation().history().size() == history_before && open_fresh_chat(actual))
        {
            ui_.status("! chat context limit reached; continuing in a fresh chat\n");
            actual_storage = std::move(pending_handoff_prompt_);
            pending_handoff_prompt_.clear();
            actual = actual_storage;
            result = transport_->operations().send(actual, loop_.summarize);
        }
        ui_.prose(aliases_.reveal(result.answer));
        if (result.status == 0) {
            last_answer_ = result.answer;
        }

        bool const no_action = !result.used_site_tools && !has_tool_calls(result.answer);
        if (!switched_model_ && !fallback_.empty() &&
            (result.used_site_tools || (saw_no_action_ && no_action && tools_.can_edit())))
        {
            if (auto replacement = open_transport(fallback_, tspec_, false)) {
                switched_model_ = true;
                active_model_   = fallback_;
                transport_      = std::move(replacement);
                transport_->conversation().set_catalog_fingerprint(fingerprint_);
                loop_.summarize =
                  native_ ? make_api_summarizer(transport_->session()) : std::function<std::string(std::string_view)>{};
                send_initial_next_ = true;
                ui_.status("! the model did not use the tools; retrying with " + fallback_ + "\n");
            }
        }
        saw_no_action_ = no_action;
        return result;
    }

    void agent_context::after_turn() {
        transport_->operations().save();
    }

    void agent_context::save() {
        if (transport_ != nullptr) {
            transport_->operations().save();
        }
    }

    void agent_context::set_final_step(bool const final) {
        if (native_ && transport_ != nullptr) {
            transport_->conversation().set_tool_choice(final ? "none" : "");
        }
    }

    std::string agent_context::pending_background() {
        return collect_pending_background();
    }

    loop_options agent_context::make_loop_options() const {
        loop_options loop;
        loop.max_turns           = flags_.max_turns;
        loop.max_calls_per_turn  = flags_.max_calls_per_turn;
        loop.tool_head_lines     = flags_.tool_head_lines;
        loop.tool_max_bytes      = flags_.tool_max_bytes;
        loop.transcript          = flags_.transcript;
        loop.show_tools          = flags_.show_tools;
        loop.context_tokens      = flags_.context_tokens;
        loop.reserved_completion = flags_.reserved_completion;
        loop.safety_margin       = flags_.safety_margin;
        loop.focus               = flags_.focus;
        loop.max_steps_prompt    = flags_.max_steps_prompt;
        if (!flags_.max_turns_set) {
            loop.max_turns = chat_mode_ ? kChatMaxTurns : 0;
        }
        return loop;
    }

    resolved_permission agent_context::resolve(permission_gate gate) {
        dynamic_scope const scope{agent_view_};
        return compose_gate(std::move(gate), std::move(transport_policy_));
    }

    void agent_context::append_session_text(std::string_view const text) {
        if (!session_context_.empty() && !session_context_.ends_with('\n')) {
            session_context_ += '\n';
        }
        session_context_ += text;
    }

    void agent_context::append_recent_tool_blocks(std::string_view const blocks) {
        constexpr std::size_t kMaxRecentBytes = std::size_t{128} * 1024;
        if (!recent_tool_blocks_.empty() && !recent_tool_blocks_.ends_with('\n')) {
            recent_tool_blocks_ += '\n';
        }
        recent_tool_blocks_.append(blocks);
        if (recent_tool_blocks_.size() > kMaxRecentBytes) {
            recent_tool_blocks_.erase(0, recent_tool_blocks_.size() - kMaxRecentBytes);
        }
    }

    co_task<ai::turn_result> agent_context::ai(std::string_view const prompt) {
        co_return turn(prompt);
    }

    co_task<std::optional<tool_batch>> agent_context::run_tools(std::string_view const answer) {
        auto batch = co_await runner_->run_text(answer);
        if (!batch) {
            co_return std::nullopt;
        }
        append_recent_tool_blocks(batch->blocks);
        append_session_text(batch->blocks);
        co_return batch;
    }

    co_task<std::optional<tool_batch>> agent_context::run_native_tools(std::vector<ai::native_call> const& calls) {
        auto batch = co_await runner_->run_native(calls, operations());
        if (!batch) {
            co_return std::nullopt;
        }
        append_recent_tool_blocks(batch->blocks);
        append_session_text(batch->blocks);
        co_return batch;
    }

    std::string agent_context::tool_prompt(std::string_view const blocks) const {
        std::string const tool_text = truncate_tool_blocks(blocks, loop_.tool_head_lines, loop_.tool_max_bytes);
        auto const        compacted = ai::compaction::compact_text(tool_text, limits_, compact_options_);
        return loop_.tool_result_prefix + compacted.text;
    }

    std::string agent_context::compact_transcript(std::string_view const transcript) const {
        ai::compaction::options final_options = compact_options_;
        final_options.summarize               = {};
        auto report                           = ai::compaction::compact_text(transcript, limits_, final_options);
        return std::move(report.text);
    }

    no_tool_call_decision agent_context::no_tool_call(no_tool_call_context const& info) const {
        if (policy_.on_no_tool_call) {
            return policy_.on_no_tool_call(info);
        }
        return {};
    }

    bool agent_context::tools_failed() const noexcept {
        return runner_ != nullptr && runner_->last_failed();
    }

    bool agent_context::tools_cancelled() const noexcept {
        return runner_ != nullptr && runner_->last_cancelled();
    }

    void agent_context::finish(loop_result const& result) {
        dynamic_scope const scope{*ctx_};
        save();
        if (result.status != 0) {
            throw soft_error{"ai.agent: " + result.error + "\n",
                             std::string(context.out()),
                             context.no_clipboard(),
                             context.input().piped()};
        }
        if (result.cancelled) {
            throw tool_error{130,
                             "ai.agent: cancelled\n",
                             std::string(context.out()),
                             context.no_clipboard(),
                             context.input().piped()};
        }
        if (result.exhausted) {
            ui_.status(
              "! stopped after " + std::to_string(result.turns) + " turns while the model was still calling tools\n");
        }

        std::string const out =
          aliases_.reveal(flags_.transcript ? compact_transcript(result.transcript) : result.answer);
        context.set_output(out);
        context.published().set(fact_keys::ai_provider, provider_);
        context.published().set(fact_keys::agent, flags_.agent);
        if (!aliases_.empty()) {
            context.published().set(fact_keys::path_alias, alias::encode(aliases_));
        }
        if (!out.empty()) {
            context.published().set(fact_keys::ai_answer, out);
        }
    }

} // namespace dana::agents
