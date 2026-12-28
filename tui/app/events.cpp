#include "../../core/state.hpp"
#include "../text.hpp"
#include "app.hpp"
#include "detail/chain.hpp"
#include "detail/formatting.hpp"

namespace dana::tui {

    namespace {

        constexpr std::size_t kLogLimit = 4000;

    } // namespace

    void app::on_update(acp::update const& update) {
        if (update.kind == "agent_changed") {
            apply_agent_from_engine(update.agent);
            return;
        }
        if (update.kind == "chain_script") {
            script_ = update.text;
            return;
        }
        if (update.kind == "chain_context") {
            // The built script panel already shows what was added, and a note's
            // delta duplicates the message the user just typed. Don't echo it.
            return;
        }
        if (update.kind == "chain_output") {
            // `.cli`, `.list` and friends produce real output, not just context.
            // A folded-only update (empty text) still applies to an entry that
            // was already streamed.
            if (!update.message_id.empty()) {
                if (auto* existing = find_entry(update.message_id); existing != nullptr) {
                    existing->text   += update.text;
                    existing->folded  = existing->folded || update.folded;
                    return;
                }
            }
            if (!update.text.empty()) {
                add_entry(entry_kind::output, update.text, {}, {}, update.message_id, update.plain, update.folded);
                transcript_.back().turn = current_turn_;
            }
            return;
        }
        if (update.kind == "session_title") {
            if (!update.title.empty()) {
                session_title_ = update.title;
                if (active_tab_ >= 0 && std::cmp_less(active_tab_, tabs_.size())) {
                    tabs_.at(static_cast<std::size_t>(active_tab_)).title = update.title;
                }
            }
            return;
        }
        if (update.kind == "session_usage") {
            input_tokens_   = update.input_tokens;
            output_tokens_  = update.output_tokens;
            total_tokens_   = update.total_tokens;
            context_tokens_ = update.context_tokens;
            context_limit_  = update.context_limit;
            if (!update.model.empty()) {
                model_ = update.model;
            }
            if (active_tab_ >= 0 && std::cmp_less(active_tab_, tabs_.size())) {
                tab& value           = tabs_.at(static_cast<std::size_t>(active_tab_));
                value.input_tokens   = input_tokens_;
                value.output_tokens  = output_tokens_;
                value.total_tokens   = total_tokens_;
                value.context_tokens = context_tokens_;
                value.context_limit  = context_limit_;
                if (!update.model.empty()) {
                    value.model = update.model;
                }
            }
            return;
        }
        if (update.kind == "message_meta") {
            if (auto* target = find_entry(update.message_id); target != nullptr) {
                if (!update.agent.empty()) {
                    target->agent = update.agent;
                }
                if (!update.model.empty()) {
                    target->model = update.model;
                }
                if (update.duration_ms >= 0) {
                    target->duration_ms = update.duration_ms;
                }
                if (!update.usage.empty()) {
                    target->usage = update.usage;
                }
            }
            return;
        }
        if (update.kind == "agent_message_chunk") {
            if (update.text.empty()) {
                return;
            }
            if (!update.message_id.empty()) {
                auto const iter = message_index_.find(update.message_id);
                if (iter != message_index_.end() && iter->second < transcript_.size()) {
                    auto& target  = transcript_.at(iter->second);
                    target.text  += update.text;
                    if (!update.agent.empty()) {
                        target.agent = update.agent;
                    }
                    if (!update.model.empty()) {
                        target.model = update.model;
                    }
                    if (update.duration_ms >= 0) {
                        target.duration_ms = update.duration_ms;
                    }
                    if (!update.usage.empty()) {
                        target.usage = update.usage;
                    }
                    return;
                }
                std::size_t const index = transcript_.size();
                add_entry(entry_kind::assistant, update.text, {}, {}, update.message_id);
                auto& target = transcript_.back();
                target.turn  = current_turn_;
                if (!update.agent.empty()) {
                    target.agent = update.agent;
                }
                if (!update.model.empty()) {
                    target.model = update.model;
                }
                if (update.duration_ms >= 0) {
                    target.duration_ms = update.duration_ms;
                }
                if (!update.usage.empty()) {
                    target.usage = update.usage;
                }
                message_index_[update.message_id] = index;
                return;
            }
            if (!transcript_.empty() && transcript_.back().kind == entry_kind::assistant) {
                transcript_.back().text += update.text;
            } else {
                add_entry(entry_kind::assistant, update.text);
                transcript_.back().turn = current_turn_;
            }
            return;
        }

        if (update.kind == "agent_thought_chunk") {
            if (update.text.empty()) {
                return;
            }
            if (!update.message_id.empty()) {
                auto const iter = thought_index_.find(update.message_id);
                if (iter != thought_index_.end() && iter->second < transcript_.size()) {
                    transcript_.at(iter->second).text += update.text;
                    return;
                }
                std::size_t const index = transcript_.size();
                add_entry(entry_kind::thought, update.text, {}, {}, update.message_id);
                transcript_.back().turn           = current_turn_;
                thought_index_[update.message_id] = index;
                return;
            }
            if (!transcript_.empty() && transcript_.back().kind == entry_kind::thought) {
                transcript_.back().text += update.text;
            } else {
                add_entry(entry_kind::thought, update.text);
                transcript_.back().turn = current_turn_;
            }
            return;
        }

        if (update.kind == "tool_call") {
            entry* target = find_entry(update.tool_call_id);
            if (target == nullptr) {
                add_entry(entry_kind::tool, {}, update.title, update.status, update.tool_call_id);
                transcript_.back().turn = current_turn_;
            } else {
                target->title  = update.title;
                target->status = update.status;
            }
            return;
        }

        if (update.kind == "tool_call_update") {
            entry* target = find_entry(update.tool_call_id);
            if (target == nullptr) {
                add_entry(entry_kind::tool, {}, update.title, update.status, update.tool_call_id);
                transcript_.back().turn = current_turn_;
                target                  = &transcript_.back();
            }
            if (!update.status.empty()) {
                target->status = update.status;
            }
            if (!update.text.empty()) {
                target->detail = update.text;
            }
            if (update.folded) {
                target->folded = true;
            }
            if (!update.agent.empty()) {
                target->agent = update.agent;
            }
            if (!update.model.empty()) {
                target->model = update.model;
            }
            if (update.duration_ms >= 0) {
                target->duration_ms = update.duration_ms;
            }
            if (!update.usage.empty()) {
                target->usage = update.usage;
            }
            return;
        }
    }

    void app::on_permission(acp::permission_request const& request) {
        dismiss_completions();
        permission_     = request;
        has_permission_ = true;
        overlay_        = overlay::permission;
        overlay_index_  = 0;
    }

    void app::on_prompt_done(bool success, std::string const& reason, std::string const& error) {
        busy_ = false;
        save_active_tab();
        persist_workspace();
        if (!success) {
            add_entry(entry_kind::error, error.empty() ? "the turn failed" : error);
            transcript_.back().turn = current_turn_;
            status_                 = "failed";
            return;
        }
        if (reason == "cancelled") {
            status_ = "cancelled";
        } else if (reason == "max_turn_requests") {
            status_ = "turn limit reached";
        } else {
            status_.clear();
        }
    }

    void app::on_log(std::string_view text) {
        log_.append(text);
        if (log_.size() > kLogLimit) {
            log_.erase(0, log_.size() - kLogLimit);
        }
    }

    void app::on_resize() {
        // The next render reads the new size from the terminal.
    }

    void app::on_agent_exit() {
        busy_ = false;
        add_entry(entry_kind::error, "The agent process exited. Restart with Ctrl+M or quit.");
        status_ = "agent exited";
    }

} // namespace dana::tui
