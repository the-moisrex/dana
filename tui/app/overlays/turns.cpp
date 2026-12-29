#include "../../../acp/session.hpp"
#include "../../../core/state.hpp"
#include "../../../core/strings.hpp"
#include "../../types.hpp"
#include "../app.hpp"
#include "../detail/formatting.hpp"
#include "helpers.hpp"
#include "list.hpp"

#include <algorithm>
#include <cstddef>
#include <format>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace dana::tui {

    namespace {

        constexpr int kTurnsPanelWidth  = 72;
        constexpr int kTurnPreviewWidth = 48;

        std::string turn_preview(std::string_view text) {
            auto const newline = text.find('\n');
            if (newline != std::string_view::npos) {
                text = text.substr(0, newline);
            }
            text = dana::text::trim_view(text);
            if (text.empty()) {
                return "(empty)";
            }
            return detail::clip_to_width(std::string(text), kTurnPreviewWidth);
        }

    } // namespace

    void app::open_turns(bool const fork_mode) {
        if (busy_) {
            return;
        }
        if (session_id_.empty()) {
            status_ = "no active session";
            return;
        }
        dismiss_completions();
        turn_marks_.clear();

        std::string       error;
        auto              record       = dana::acp::load(session_id_, error);
        std::string const empty_status = fork_mode ? "no turns to fork" : "no turns to revert";
        if (!record) {
            status_ = error.empty() ? empty_status : error;
            return;
        }
        std::size_t const count = dana::acp::turn_boundary_count(*record);
        if (count == 0) {
            status_ = empty_status;
            return;
        }
        for (std::size_t i = 0; i < count; ++i) {
            auto const& mark = record->turns.at(i);
            turn_mark   item;
            item.boundary = i;
            item.text     = mark.value("text", std::string{});
            item.ts       = mark.value("ts", std::int64_t{0});
            turn_marks_.push_back(std::move(item));
        }
        if (fork_mode) {
            turn_mark head;
            head.boundary = count;
            head.head     = true;
            turn_marks_.push_back(std::move(head));
        }

        turn_fork_  = fork_mode;
        overlay_    = overlay::turns;
        list_       = {};
        list_.index = static_cast<int>(turn_marks_.size()) - 1;
    }

    void app::build_turns(screen& target, int width, int height) {
        overlay_labels_.clear();
        overlay_hints_.clear();
        overlay_labels_.reserve(turn_marks_.size());
        overlay_hints_.reserve(turn_marks_.size());
        for (auto const& item : turn_marks_) {
            std::string label;
            std::string preview;
            if (item.head) {
                label   = "head";
                preview = "(keep all turns)";
            } else {
                label   = std::to_string(item.boundary + 1);
                preview = turn_preview(item.text);
            }
            overlay_labels_.push_back(std::format("{}. {}", label, preview));
            overlay_hints_.push_back(item.ts > 0 ? detail::relative_time(static_cast<double>(item.ts)) : std::string{});
        }
        overlay_rows_.clear();
        overlay_rows_.reserve(overlay_labels_.size());
        for (std::size_t index = 0; index < overlay_labels_.size(); ++index) {
            overlay_rows_.emplace_back(overlay_labels_.at(index), overlay_hints_.at(index));
        }

        std::string const    title = turn_fork_ ? "Fork from turn" : "Revert to turn";
        detail::list_overlay options;
        options.title       = title;
        options.footer      = turn_fork_ ? "Enter fork · Esc cancel" : "Enter revert · Esc cancel";
        options.rows        = overlay_rows_;
        options.lines       = &overlay_lines_;
        options.state       = &list_;
        options.panel_width = kTurnsPanelWidth;
        (void) detail::paint_list_overlay(target, width, height, options, theme_);
    }

    bool app::handle_turns_key(key_event const& event) {
        int const count = static_cast<int>(turn_marks_.size());
        if (detail::list_navigate(event, count, list_, detail::list_selection::single)) {
            return true;
        }
        if (event.kind == key_kind::enter) {
            if (list_.index >= 0 && std::cmp_less(list_.index, turn_marks_.size())) {
                auto const boundary = turn_marks_.at(static_cast<std::size_t>(list_.index)).boundary;
                bool const fork     = turn_fork_;
                overlay_            = overlay::none;
                turn_marks_.clear();
                if (fork) {
                    perform_fork(boundary);
                } else {
                    perform_revert(boundary);
                }
            }
            return true;
        }
        return true;
    }

    void app::perform_revert(std::size_t const boundary) {
        if (busy_ || session_id_.empty()) {
            return;
        }

        std::string message;
        std::string error;
        if (auto record = dana::acp::load(session_id_, error)) {
            if (std::cmp_less(boundary, dana::acp::turn_boundary_count(*record))) {
                message = record->turns.at(boundary).value("text", std::string{});
            }
        }
        if (message.empty()) {
            for (auto const& item : transcript_) {
                if (item.kind == entry_kind::user && std::cmp_equal(item.turn, boundary)) {
                    message = item.text;
                    break;
                }
            }
        }
        if (message.empty()) {
            status_ = "no message for that turn";
            return;
        }

        if (!pending_revert_) {
            pending_revert_draft_  = composer_.text();
            pending_revert_cursor_ = composer_.cursor();
        }
        pending_revert_          = true;
        pending_revert_boundary_ = boundary;
        pending_revert_session_  = session_id_;
        composer_.set_text(message);
        dismiss_completions();
        status_ = std::format("revert to turn {} · edit and Enter, Esc cancels", boundary + 1);
    }

    void app::cancel_pending_revert(bool const restore_draft) {
        if (!pending_revert_) {
            return;
        }
        pending_revert_          = false;
        pending_revert_boundary_ = 0;
        pending_revert_session_.clear();
        if (restore_draft) {
            composer_.set_text(pending_revert_draft_);
            composer_.set_cursor(pending_revert_cursor_);
        }
        pending_revert_draft_.clear();
        pending_revert_cursor_ = 0;
        dismiss_completions();
    }

    bool app::commit_pending_revert() {
        if (!pending_revert_) {
            return true;
        }
        std::size_t const boundary = pending_revert_boundary_;
        std::string const old_id   = session_id_;
        std::string       error;

        if (boundary == 0) {
            std::string new_id;
            bool        live = false;
            if (client_->alive()) {
                std::string resolved_model;
                auto const  identifier = client_->new_session(options_.cwd, error, agent_, &resolved_model);
                if (!identifier) {
                    status_ = error.empty() ? "revert failed" : "revert failed: " + error;
                    return false;
                }
                new_id = *identifier;
                live   = true;
                if (provider_.empty()) {
                    model_.clear();
                } else if (!resolved_model.empty()) {
                    model_ = resolved_model;
                }
            } else {
                new_id = state::make_id("sess_");
            }
            if (client_->alive() && !old_id.empty()) {
                std::string ignored;
                (void) client_->close_session(old_id, ignored);
            }
            cancel_pending_revert(false);
            replace_active_tab_fresh(new_id, live);
            status_ = "reverted to start";
            return true;
        }

        std::optional<std::string> forked_id;
        if (client_->alive() && !needs_resume_) {
            forked_id = client_->fork_session(old_id, static_cast<std::int64_t>(boundary), error);
        } else if (auto forked = dana::acp::fork_session(old_id, boundary, error)) {
            forked_id = forked->id;
        }
        if (!forked_id) {
            status_ = error.empty() ? "revert failed" : "revert failed: " + error;
            return false;
        }
        if (client_->alive() && !old_id.empty()) {
            std::string ignored;
            (void) client_->close_session(old_id, ignored);
        }
        cancel_pending_revert(false);
        replace_active_tab(*forked_id);
        status_ = "reverted session";
        return true;
    }

    void app::perform_fork(std::size_t const boundary) {
        if (busy_ || session_id_.empty()) {
            return;
        }
        if (boundary == 0) {
            status_ = "cannot fork before the first turn";
            return;
        }

        std::string                error;
        std::optional<std::string> forked_id;
        if (client_->alive() && !needs_resume_) {
            forked_id = client_->fork_session(session_id_, static_cast<std::int64_t>(boundary), error);
        } else if (auto forked = dana::acp::fork_session(session_id_, boundary, error)) {
            forked_id = forked->id;
        }
        if (!forked_id) {
            status_ = error.empty() ? "fork failed" : "fork failed: " + error;
            return;
        }
        open_tab(*forked_id);
        status_ = "forked session";
    }

} // namespace dana::tui
