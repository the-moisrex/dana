#include "../../core/state.hpp"
#include "../text.hpp"
#include "app.hpp"

namespace dana::tui {

    void app::save_active_tab() {
        if (active_tab_ < 0 || std::cmp_greater_equal(active_tab_, tabs_.size())) {
            return;
        }
        tab& value           = tabs_.at(static_cast<std::size_t>(active_tab_));
        value.session_id     = session_id_;
        value.title          = session_title_;
        value.agent          = agent_;
        value.model          = model_;
        value.transcript     = transcript_;
        value.scroll         = scroll_;
        value.input_tokens   = input_tokens_;
        value.output_tokens  = output_tokens_;
        value.total_tokens   = total_tokens_;
        value.context_tokens = context_tokens_;
        value.context_limit  = context_limit_;
    }

    void app::activate_tab(int const index) {
        if (busy_ || index < 0 || std::cmp_greater_equal(index, tabs_.size()) || index == active_tab_) [[unlikely]] {
            return;
        }
        if (pending_revert_) {
            cancel_pending_revert(true);
        }
        save_active_tab();
        active_tab_    = index;
        session_id_    = tabs_.at(static_cast<std::size_t>(index)).session_id;
        session_title_ = tabs_.at(static_cast<std::size_t>(index)).title;
        agent_         = tabs_.at(static_cast<std::size_t>(index)).agent;
        model_         = tabs_.at(static_cast<std::size_t>(index)).model;
        update_agent_index();
        transcript_     = tabs_.at(static_cast<std::size_t>(index)).transcript;
        current_turn_   = next_turn_index();
        scroll_         = tabs_.at(static_cast<std::size_t>(index)).scroll;
        input_tokens_   = tabs_.at(static_cast<std::size_t>(index)).input_tokens;
        output_tokens_  = tabs_.at(static_cast<std::size_t>(index)).output_tokens;
        total_tokens_   = tabs_.at(static_cast<std::size_t>(index)).total_tokens;
        context_tokens_ = tabs_.at(static_cast<std::size_t>(index)).context_tokens;
        context_limit_  = tabs_.at(static_cast<std::size_t>(index)).context_limit;
        message_index_.clear();
        thought_index_.clear();
        needs_resume_ = !tabs_.at(static_cast<std::size_t>(index)).live;
        persist_workspace();
    }

    void app::open_tab(std::string_view identifier) {
        if (pending_revert_) {
            cancel_pending_revert(true);
        }
        save_active_tab();

        tab value;
        value.session_id = identifier;
        value.agent      = agent_;
        std::string error;
        bool        chain_mode = true;
        if (auto stored = state::load_session(identifier, error)) {
            value.title = stored->title;
            chain_mode  = stored->provider.empty();
            if (!stored->agent.empty()) {
                value.agent = stored->agent;
            }
            value.model = stored->model;
            restore_tab_usage(value, stored->metadata, stored->tokens_input, stored->tokens_output);
        }
        load_session_entries(value.transcript, identifier, chain_mode);

        tabs_.push_back(std::move(value));
        active_tab_    = static_cast<int>(tabs_.size()) - 1;
        session_id_    = identifier;
        session_title_ = tabs_.back().title;
        agent_         = tabs_.back().agent;
        model_         = tabs_.back().model;
        update_agent_index();
        transcript_     = tabs_.back().transcript;
        current_turn_   = next_turn_index();
        scroll_         = 0;
        input_tokens_   = tabs_.back().input_tokens;
        output_tokens_  = tabs_.back().output_tokens;
        total_tokens_   = tabs_.back().total_tokens;
        context_tokens_ = tabs_.back().context_tokens;
        context_limit_  = tabs_.back().context_limit;
        message_index_.clear();
        thought_index_.clear();
        needs_resume_ = true;
        persist_workspace();
    }

    void app::replace_active_tab(std::string_view identifier) {
        tab value;
        value.session_id = identifier;
        value.agent      = agent_;
        std::string error;
        bool        chain_mode = true;
        if (auto stored = state::load_session(identifier, error)) {
            value.title = stored->title;
            chain_mode  = stored->provider.empty();
            if (!stored->agent.empty()) {
                value.agent = stored->agent;
            }
            value.model = stored->model;
            restore_tab_usage(value, stored->metadata, stored->tokens_input, stored->tokens_output);
        }
        load_session_entries(value.transcript, identifier, chain_mode);

        if (active_tab_ >= 0 && std::cmp_less(active_tab_, tabs_.size())) {
            tabs_.at(static_cast<std::size_t>(active_tab_)) = std::move(value);
        } else {
            tabs_.push_back(std::move(value));
            active_tab_ = static_cast<int>(tabs_.size()) - 1;
        }
        tab const& active = tabs_.at(static_cast<std::size_t>(active_tab_));
        session_id_       = identifier;
        session_title_    = active.title;
        agent_            = active.agent;
        model_            = active.model;
        update_agent_index();
        transcript_     = active.transcript;
        current_turn_   = next_turn_index();
        scroll_         = 0;
        input_tokens_   = active.input_tokens;
        output_tokens_  = active.output_tokens;
        total_tokens_   = active.total_tokens;
        context_tokens_ = active.context_tokens;
        context_limit_  = active.context_limit;
        message_index_.clear();
        thought_index_.clear();
        needs_resume_ = true;
        persist_workspace();
    }

    void app::replace_active_tab_fresh(std::string const& identifier, bool const live) {
        tab value;
        value.session_id = identifier;
        value.agent      = agent_;
        value.model      = model_;
        value.live       = live;
        if (active_tab_ >= 0 && std::cmp_less(active_tab_, tabs_.size())) {
            tabs_.at(static_cast<std::size_t>(active_tab_)) = std::move(value);
        } else {
            tabs_.push_back(std::move(value));
            active_tab_ = static_cast<int>(tabs_.size()) - 1;
        }
        session_id_ = identifier;
        session_title_.clear();
        needs_resume_   = !live;
        input_tokens_   = 0;
        output_tokens_  = 0;
        total_tokens_   = 0;
        context_tokens_ = 0;
        context_limit_  = 0;
        clear_transcript();
        scroll_ = 0;
        add_entry(entry_kind::info, "New session.");
        persist_workspace();
    }

    void app::close_tab(int index) {
        if (busy_ || index < 0 || std::cmp_greater_equal(index, tabs_.size())) {
            return;
        }
        if (pending_revert_) {
            cancel_pending_revert(true);
        }
        if (tabs_.size() == 1) {
            // Closing the last tab resets the conversation instead of quitting:
            // the TUI stays open with a clean session. Do not close the session
            // first: `session/reset` needs it to still exist so the stored
            // history/timeline is dropped instead of resurrected on restart.
            clear_active_session();
            composer_.clear();
            dismiss_completions();
            return;
        }
        if ((index == active_tab_) && (!session_id_.empty())) {
            std::string error;
            (void) client_->close_session(session_id_, error);
        }
        tabs_.erase(tabs_.begin() + index);
        if (active_tab_ > index) {
            --active_tab_;
        } else if (active_tab_ == index) {
            active_tab_ = std::min(index, static_cast<int>(tabs_.size()) - 1);
            session_id_ = tabs_.at(static_cast<std::size_t>(active_tab_)).session_id;
            agent_      = tabs_.at(static_cast<std::size_t>(active_tab_)).agent;
            model_      = tabs_.at(static_cast<std::size_t>(active_tab_)).model;
            update_agent_index();
            transcript_     = tabs_.at(static_cast<std::size_t>(active_tab_)).transcript;
            current_turn_   = next_turn_index();
            scroll_         = tabs_.at(static_cast<std::size_t>(active_tab_)).scroll;
            input_tokens_   = tabs_.at(static_cast<std::size_t>(active_tab_)).input_tokens;
            output_tokens_  = tabs_.at(static_cast<std::size_t>(active_tab_)).output_tokens;
            total_tokens_   = tabs_.at(static_cast<std::size_t>(active_tab_)).total_tokens;
            context_tokens_ = tabs_.at(static_cast<std::size_t>(active_tab_)).context_tokens;
            context_limit_  = tabs_.at(static_cast<std::size_t>(active_tab_)).context_limit;
            message_index_.clear();
            thought_index_.clear();
            needs_resume_ = !tabs_.at(static_cast<std::size_t>(active_tab_)).live;
        }
        persist_workspace();
    }

    void app::next_tab() {
        if (tabs_.size() < 2) {
            return;
        }
        activate_tab((active_tab_ + 1) % static_cast<int>(tabs_.size()));
    }

    void app::previous_tab() {
        if (tabs_.size() < 2) {
            return;
        }
        activate_tab((active_tab_ - 1 + static_cast<int>(tabs_.size())) % static_cast<int>(tabs_.size()));
    }

    void app::persist_workspace() {
        if (options_.cwd.empty()) {
            return;
        }
        save_active_tab();
        state::workspace_record record;
        record.directory = options_.cwd;
        for (auto const& value : tabs_) {
            if (value.session_id.empty()) {
                continue;
            }
            // Empty sessions are never stored, so don't remember them either:
            // restoring an id with no row would make the next prompt resume a
            // session the agent cannot load.
            std::string error;
            if (state::load_session(value.session_id, error)) {
                record.open.push_back(value.session_id);
            }
        }
        record.active = session_id_;
        std::string error;
        (void) state::set_workspace(record, error);
    }

    void app::restore_workspace() {
        std::string error;
        auto        record = state::workspace(options_.cwd, error);
        if (!record || record->open.empty()) {
            return;
        }
        for (auto const& identifier : record->open) {
            if (identifier.empty()) {
                continue;
            }
            tab value;
            value.session_id = identifier;
            bool chain_mode  = true;
            auto stored      = state::load_session(identifier, error);
            if (!stored) {
                // The workspace can outlive a session that was never prompted
                // (empty sessions are not stored), so drop stale ids.
                continue;
            }
            value.title = stored->title;
            chain_mode  = stored->provider.empty();
            if (!stored->agent.empty()) {
                value.agent = stored->agent;
            }
            value.model = stored->model;
            restore_tab_usage(value, stored->metadata, stored->tokens_input, stored->tokens_output);
            load_session_entries(value.transcript, identifier, chain_mode);
            tabs_.push_back(std::move(value));
        }
        if (tabs_.empty()) {
            return;
        }
        int active = 0;
        for (std::size_t i = 0; i < tabs_.size(); ++i) {
            if (tabs_.at(i).session_id == record->active) {
                active = static_cast<int>(i);
            }
        }
        active_tab_    = active;
        session_id_    = tabs_.at(static_cast<std::size_t>(active)).session_id;
        session_title_ = tabs_.at(static_cast<std::size_t>(active)).title;
        agent_         = tabs_.at(static_cast<std::size_t>(active)).agent;
        model_         = tabs_.at(static_cast<std::size_t>(active)).model;
        update_agent_index();
        transcript_     = tabs_.at(static_cast<std::size_t>(active)).transcript;
        current_turn_   = next_turn_index();
        scroll_         = tabs_.at(static_cast<std::size_t>(active)).scroll;
        input_tokens_   = tabs_.at(static_cast<std::size_t>(active)).input_tokens;
        output_tokens_  = tabs_.at(static_cast<std::size_t>(active)).output_tokens;
        total_tokens_   = tabs_.at(static_cast<std::size_t>(active)).total_tokens;
        context_tokens_ = tabs_.at(static_cast<std::size_t>(active)).context_tokens;
        context_limit_  = tabs_.at(static_cast<std::size_t>(active)).context_limit;
        needs_resume_   = true;
    }

} // namespace dana::tui
