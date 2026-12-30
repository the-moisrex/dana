#include "../../core/state.hpp"
#include "../text.hpp"
#include "app.hpp"
#include "detail/chain.hpp"
#include "detail/formatting.hpp"

namespace dana::tui {

    namespace {

        constexpr std::size_t kLogLimit = 4000;

        bool tool_is_active(std::string_view const status) {
            return status.empty() || status == "in_progress" || status == "pending";
        }

        bool tool_is_finished(std::string_view const status) {
            return status == "completed" || status == "failed" || status == "cancelled";
        }

        int exit_code_for_status(std::string_view const status) {
            if (status == "completed") {
                return 0;
            }
            if (status == "cancelled") {
                return 130;
            }
            if (status == "failed") {
                return 1;
            }
            return -1;
        }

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
                    if (!update.agent.empty()) {
                        existing->agent = update.agent;
                    }
                    if (update.exit_code >= 0) {
                        existing->exit_code = update.exit_code;
                    }
                    return;
                }
            }
            if (!update.text.empty()) {
                add_entry(entry_kind::output, update.text, {}, {}, update.message_id, update.plain, update.folded);
                auto& target     = transcript_.back();
                target.turn      = current_turn_;
                target.agent     = update.agent.empty() ? agent_ : update.agent;
                target.exit_code = update.exit_code;
            }
            return;
        }
        if (update.kind == "component") {
            auto const kind =
              !update.component_kind.empty() ? update.component_kind : update.raw.value("kind", std::string{});
            auto const data    = update.component_data.is_object()
                                   ? update.component_data
                                   : update.raw.value("component", nlohmann::json::object());
            auto const actions = update.component_actions.is_object()
                                   ? update.component_actions
                                   : update.raw.value("actions", nlohmann::json::object());
            auto const id = !update.component_id.empty() ? update.component_id : update.raw.value("id", std::string{});
            bool const append = update.component_append || update.raw.value("append", false);
            if (kind.empty()) {
                return;
            }
            // Data leaf components already arrive as text through chain_output;
            // rendering both would duplicate them in the transcript.
            if (kind == "markdown" || kind == "table" || kind == "alert") {
                return;
            }
            nlohmann::json node{
              {     "kind", kind},
              {"component", data},
            };
            if (actions.is_object() && !actions.empty()) {
                node["actions"] = actions;
            }
            if (!id.empty()) {
                for (auto& existing : transcript_) {
                    if (existing.kind != entry_kind::component || existing.component_id != id ||
                        existing.component.value("kind", std::string{}) != kind)
                    {
                        continue;
                    }
                    if (append) {
                        auto& target = existing.component["component"];
                        for (auto const& [key, value] : data.items()) {
                            if (key == "text" && value.is_string()) {
                                target["text"] = target.value("text", std::string{}) + value.get<std::string>();
                            } else {
                                target[key] = value;
                            }
                        }
                        if (node.contains("actions")) {
                            existing.component["actions"] = node["actions"];
                        }
                    } else {
                        existing.component = std::move(node);
                    }
                    return;
                }
            }
            add_entry(entry_kind::component, {});
            auto& target        = transcript_.back();
            target.turn         = current_turn_;
            target.component    = std::move(node);
            target.component_id = id;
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
                if (update.exit_code >= 0) {
                    target->exit_code = update.exit_code;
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
                target       = &transcript_.back();
                target->turn = current_turn_;
            } else {
                if (!update.title.empty()) {
                    target->title = update.title;
                }
                if (!update.status.empty()) {
                    target->status = update.status;
                }
            }
            if (update.agent.empty()) {
                if (target->agent.empty()) {
                    target->agent = agent_;
                }
            } else {
                target->agent = update.agent;
            }
            if (tool_is_active(target->status)) {
                // Only the newest active tool stays unfolded; older entries
                // collapse back to their command line.
                for (auto& item : transcript_) {
                    if (item.kind == entry_kind::tool && &item != target) {
                        item.expanded = false;
                    }
                }
                target->expanded = true;
            } else if (tool_is_finished(target->status)) {
                target->expanded = false;
            }
            return;
        }

        if (update.kind == "tool_call_update") {
            entry* target = find_entry(update.tool_call_id);
            if (target == nullptr) {
                add_entry(entry_kind::tool, {}, update.title, update.status, update.tool_call_id);
                target       = &transcript_.back();
                target->turn = current_turn_;
            } else if (!update.title.empty()) {
                target->title = update.title;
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
            if (update.agent.empty()) {
                if (target->agent.empty()) {
                    target->agent = agent_;
                }
            } else {
                target->agent = update.agent;
            }
            if (!update.model.empty()) {
                target->model = update.model;
            }
            if (update.duration_ms >= 0) {
                target->duration_ms = update.duration_ms;
            }
            if (update.exit_code >= 0) {
                target->exit_code = update.exit_code;
            } else if (target->exit_code < 0) {
                target->exit_code = exit_code_for_status(target->status);
            }
            if (!update.usage.empty()) {
                target->usage = update.usage;
            }
            if (target->status == "in_progress" || target->status == "pending") {
                for (auto& item : transcript_) {
                    if (item.kind == entry_kind::tool && &item != target) {
                        item.expanded = false;
                    }
                }
                target->expanded = true;
            } else if (tool_is_finished(target->status)) {
                // The command just finished: fold it back to its header line.
                target->expanded = false;
            }
            return;
        }
    }

    void app::on_permission(acp::permission_request const& request) {
        dismiss_completions();
        permission_     = request;
        has_permission_ = true;
        overlay_        = overlay::permission;
        list_           = {};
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
