#include "tool_batch_runner.hpp"

#include "../core/strings.hpp"
#include "../runtime/alias.hpp"
#include "../runtime/ask_bridge.hpp"
#include "../runtime/errors.hpp"
#include "../runtime/facts.hpp"
#include "../runtime/tool_call.hpp"
#include "../runtime/tool_registry.hpp"
#include "bridge.hpp"

#include <algorithm>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace dana::agents {

    tool_batch_runner::tool_batch_runner(
      view const&             chain,
      alias::table const&     aliases,
      agent_config const&     config,
      agent_display const&    display,
      resolved_permission     permission,
      catalog_snapshot const* snapshot,
      toolset                 tools)
      : chain_(&chain),
        aliases_(&aliases),
        config_(&config),
        display_(&display),
        permission_(std::move(permission)),
        snapshot_(snapshot),
        tools_(std::move(tools)) {
        hook_ctx_.chain = &chain;
    }

    std::optional<tool_batch> tool_batch_runner::run_text(std::string_view answer) {
        std::string const revealed = aliases_->reveal(answer);
        auto              calls    = tool_call::extract(revealed);
        std::size_t const found    = calls.size();
        return execute_batch(std::move(calls), found);
    }

    std::optional<tool_batch> tool_batch_runner::run_native(std::vector<ai::native_call> const& calls,
                                                            bridge&                             transport) {
        std::vector<tool_call::call>    batch;
        std::unordered_set<std::string> answered;
        batch.reserve(calls.size());
        for (auto const& call : calls) {
            if (transport.is_answered(call.id)) {
                answered.insert(call.id);
                continue;
            }
            nlohmann::json    input = call.arguments;
            std::string const raw   = input.dump();
            if (auto const revealed = aliases_->reveal(raw); revealed != raw) {
                input = nlohmann::json::parse(revealed, nullptr, false);
                if (input.is_discarded() || !input.is_object()) {
                    input = call.arguments;
                }
            }
            tool_call::call converted;
            converted.name   = call.name;
            converted.input  = std::move(input);
            converted.id     = call.id;
            converted.source = tool_call::call_source::native;
            batch.push_back(std::move(converted));
        }

        auto const skip_note = std::string{"call already answered earlier; not re-executed"};
        if (batch.empty()) {
            std::vector<ai::tool_result_message> messages;
            messages.reserve(calls.size());
            for (auto const& call : calls) {
                messages.push_back({call.id, skip_note});
            }
            transport.append_tool_results(messages);
            transport.save();
            return tool_batch{};
        }

        auto batch_out = execute_batch(std::move(batch), calls.size());
        if (!batch_out) {
            return std::nullopt;
        }

        std::vector<ai::tool_result_message> messages;
        messages.reserve(calls.size());
        std::size_t slot = 0;
        for (auto const& call : calls) {
            if (answered.contains(call.id)) {
                messages.push_back({call.id, skip_note});
                continue;
            }
            std::string content;
            if (slot < batch_out->results.size()) {
                content = aliases_->hide(batch_out->results[slot].output);
            } else if (batch_out->results.empty()) {
                content = batch_out->blocks;
            } else {
                content = "call skipped (per-turn limit)";
            }
            messages.push_back({call.id, std::move(content)});
            ++slot;
        }
        if (!batch_out->extra.empty() && !messages.empty()) {
            messages.back().content += '\n';
            messages.back().content += batch_out->extra;
        }
        transport.append_tool_results(messages);
        transport.save();
        return batch_out;
    }

    std::optional<tool_batch> tool_batch_runner::execute_batch(std::vector<tool_call::call> calls, std::size_t found) {
        last_cancelled_ = false;
        tool_batch_options exec_options;
        exec_options.yes       = config_->yes;
        exec_options.max_calls = config_->loop.max_calls_per_turn;
        exec_options.snapshot  = snapshot_;
        exec_options.authorize = [this](tool_call::call const& call, std::string& reason) {
            return allow(permission_.gate, call, reason);
        };
        exec_options.on_start = [this](tool_call::call const& call) {
            if (display_->tool_start) {
                display_->tool_start(call);
            }
        };
        exec_options.on_result = [this](tool_call::call const& call, tool_result const& result) {
            // A chain-mode editor saw the call start over the bridge; close the
            // same entry here even if a later call aborts the batch.
            if (!config_->no_tools) {
                ask_bridge::tool_finished(
                  call.id,
                  call.name,
                  result.content,
                  to_exit_code(result.status),
                  ok(result),
                  result.folded);
            }
        };
        exec_options.permission_policy = permission_.policy.get();
        exec_options.ask               = permission_.ask;
        exec_options.on_always         = permission_.on_always;
        exec_options.ask_question      = permission_.ask_question;
        exec_options.guard             = [this](tool_call::call const& call, std::string& reason) {
            auto const* const desc = dana::find_tool(call.name);
            return desc == nullptr || desc->guard_fn == nullptr || desc->guard_fn(call, hook_ctx_, reason);
        };

        if (calls.empty()) {
            if (display_->usage) {
                display_->usage({});
            }
            return std::nullopt;
        }

        std::string       key;
        std::size_t const limit = config_->loop.max_calls_per_turn;
        std::size_t const count = limit != 0 && calls.size() > limit ? limit : calls.size();
        for (std::size_t index = 0; index < count; ++index) {
            auto const& call  = calls[index];
            key              += call.name;
            key              += '\0';
            key              += call.input.dump();
            key              += '\0';
            if (auto const* const desc = dana::find_tool(call.name); desc != nullptr && desc->repeat_key_fn != nullptr)
            {
                key += desc->repeat_key_fn(call, hook_ctx_);
            }
        }
        auto const key_hash = std::hash<std::string>{}(key);
        auto const inserted = seen_results_.insert(key_hash);
        if (!inserted.second) {
            ++repeated_results_;
            ++consecutive_repeats_;
            if (consecutive_repeats_ >= 8) {
                if (display_->status) {
                    display_->status("! stopping: the model repeated the same call too many times\n");
                }
                return std::nullopt;
            }
            if (!config_->no_tools && display_->status) {
                display_->status("  ! repeat call skipped\n");
            }
            std::string note  = "### Tool: repeat (skipped ";
            note             += std::to_string(repeated_results_);
            note             += ")\nThis exact call already ran; its result is above. Do not call it again. ";
            note             += "Make a different call or answer without a tool block.\n";
            return tool_batch{{}, aliases_->hide(note), {}};
        }
        consecutive_repeats_ = 0;

        tool_batch_result outcome;
        try {
            outcome = run_tool_calls(*chain_, std::move(calls), exec_options);
        } catch (tool_error const& cancelled) {
            // A decline (or a hard policy deny) stops the batch. The loop ends
            // the turn instead of letting the exception escape; the partial
            // blocks still describe what ran before the refusal.
            last_cancelled_ = true;
            last_failed_    = true;
            seen_results_.erase(key_hash);
            return tool_batch{{}, std::string{cancelled.partial_output()}, {}, true};
        }
        if (outcome.calls.empty()) {
            seen_results_.erase(key_hash);
            return std::nullopt;
        }
        if (outcome.failed_calls.size() == outcome.calls.size()) {
            seen_results_.erase(key_hash);
        }

        last_failed_ = std::ranges::any_of(outcome.failed_calls, [](std::string const& name) {
            auto const* const desc = dana::find_tool(name);
            return desc != nullptr && (desc->edits_files || desc->permission_action == "read");
        });

        // Post-call hooks observe each finished call (e.g. a read records the
        // file version and injects nearby instruction files).
        std::string hook_extra;
        std::string hook_status;
        for (std::size_t index = 0; index < outcome.results.size() && index < outcome.calls.size(); ++index) {
            auto const&       result = outcome.results[index];
            auto const* const desc   = dana::find_tool(result.name);
            if (desc == nullptr || desc->after_call_fn == nullptr) {
                continue;
            }
            tool_result observed;
            observed.name    = result.name;
            observed.content = result.output;
            observed.status  = result.ok ? tool_status::ok : tool_status::internal_error;
            tool_hook_output hook_out;
            desc->after_call_fn(outcome.calls[index], observed, hook_ctx_, hook_out);
            hook_extra  += hook_out.extra;
            hook_status += hook_out.status;
        }

        // Post-batch hooks run for every visible tool that declares one.
        for (auto const& descriptor : all_tools()) {
            if (descriptor.after_batch_fn == nullptr || !tools_.visible(tool_ref{&descriptor})) {
                continue;
            }
            tool_hook_output hook_out;
            descriptor.after_batch_fn(outcome, hook_ctx_, hook_out);
            hook_extra  += hook_out.extra;
            hook_status += hook_out.status;
        }

        std::string blocks = aliases_->hide(outcome.blocks);
        std::string extra;
        if (!hook_extra.empty()) {
            std::string const hidden  = aliases_->hide(hook_extra);
            blocks                   += hidden;
            extra                    += hidden;
        }
        if (!hook_status.empty() && !config_->no_tools && display_->status) {
            display_->status(hook_status);
        }
        if (!config_->no_tools) {
            if (found > outcome.calls.size() && display_->status) {
                display_->status(
                  "  ! dropped " + std::to_string(found - outcome.calls.size()) + " call(s); the per-turn limit is " +
                  std::to_string(config_->loop.max_calls_per_turn) + "\n");
            }
            if (display_->results) {
                display_->results(outcome, config_->tool_preview, config_->show_tools);
            }
        }

        bool const edited = std::ranges::any_of(outcome.calls, [](tool_call::call const& call) {
            auto const* const desc = dana::find_tool(call.name);
            return desc != nullptr && desc->edits_files;
        });

        if (edited && !config_->verify_command.empty()) {
            try {
                std::vector<std::string> verify_args{config_->verify_command};
                text::string_views const verify_views(verify_args);
                auto const  checked       = run_sub_tool(*chain_, "cli", verify_views, std::nullopt, nullptr, false);
                std::string verify_block  = "### Tool: verify\n";
                verify_block             += aliases_->hide(checked.out);
                if (!verify_block.ends_with('\n')) {
                    verify_block += '\n';
                }
                blocks += verify_block;
                extra  += verify_block;
                if (!config_->no_tools && display_->status) {
                    display_->status("  ⚙ verify " + config_->verify_command + "\n");
                }
            } catch (std::exception const& failure) {
                if (display_->status) {
                    display_->status("  ! verify failed: " + std::string(failure.what()) + "\n");
                }
            }
        }

        tool_batch batch;
        batch.results = outcome.results;
        batch.blocks  = std::move(blocks);
        batch.extra   = std::move(extra);
        return batch;
    }

} // namespace dana::agents
