#include "../../../acp/session.hpp"
#include "../../../core/state.hpp"
#include "../../../core/strings.hpp"
#include "../../types.hpp"
#include "../../ui/element.hpp"
#include "../app.hpp"
#include "../detail/formatting.hpp"
#include "helpers.hpp"

#include <algorithm>
#include <cstddef>
#include <format>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace dana::tui {

    namespace {

        constexpr int kTurnsContentWidth = 64;

        constexpr int kTurnsPanelWidth = 72;

        constexpr int kTurnsPanelHeight = 20;

        std::string turn_preview(std::string_view text) {
            auto const newline = text.find('\n');
            if (newline != std::string_view::npos) {
                text = text.substr(0, newline);
            }
            text = dana::text::trim_view(text);
            if (text.empty()) {
                return "(empty)";
            }
            return detail::clip_to_width(std::string(text), 48);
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

        std::string error;
        auto        record = dana::acp::load(session_id_, error);
        if (!record) {
            status_ = error.empty() ? (fork_mode ? "no turns to fork" : "no turns to revert") : error;
            return;
        }
        std::size_t const count = dana::acp::turn_boundary_count(*record);
        if (count == 0) {
            status_ = fork_mode ? "no turns to fork" : "no turns to revert";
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

        turn_fork_     = fork_mode;
        overlay_       = overlay::turns;
        overlay_index_ = static_cast<int>(turn_marks_.size()) - 1;
    }

    void app::build_turns(screen& target, int width, int height) {
        std::vector<std::pair<std::string, std::string>> rows;
        rows.reserve(turn_marks_.size());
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
            std::string hint = item.ts > 0 ? detail::relative_time(static_cast<double>(item.ts)) : std::string{};
            rows.emplace_back(std::format("{}. {}", label, preview), std::move(hint));
        }

        std::string const footer  = turn_fork_ ? "Enter fork · Esc cancel" : "Enter revert · Esc cancel";
        element           content = box(
          direction::vertical,
          {
            text(detail::list_lines(rows,
                                    overlay_index_,
                                    theme_.panel_style(),
                                    theme_.base().with_bg(theme_.selection),
                                    kTurnsContentWidth),
                 0,
                 1),
            text({detail::make_line(footer, theme_.dim().with_bg(theme_.panel))}, 1, 0),
          },
          0,
          1);
        content.pad_x = 1;
        content.pad_y = 1;

        element panel = box(direction::vertical, {std::move(content)}, 0, 1);
        panel.border  = true;
        panel.title   = turn_fork_ ? "Fork from turn" : "Revert to turn";
        panel.st      = theme_.panel_style();
        layout(panel, detail::centered(width, height, kTurnsPanelWidth, kTurnsPanelHeight));
        paint(panel, target);
    }

    bool app::handle_turns_key(key_event const& event) {
        if (event.kind == key_kind::up) {
            overlay_index_ = std::max(0, overlay_index_ - 1);
            return true;
        }
        if (event.kind == key_kind::down) {
            overlay_index_ = std::min(std::max(0, static_cast<int>(turn_marks_.size()) - 1), overlay_index_ + 1);
            return true;
        }
        if (event.kind == key_kind::enter) {
            if (overlay_index_ >= 0 && std::cmp_less(overlay_index_, turn_marks_.size())) {
                auto const boundary = turn_marks_.at(static_cast<std::size_t>(overlay_index_)).boundary;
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
            if (boundary < dana::acp::turn_boundary_count(*record)) {
                message = record->turns.at(boundary).value("text", std::string{});
            }
        }
        if (message.empty()) {
            for (auto const& item : transcript_) {
                if (item.kind == entry_kind::user && item.turn == static_cast<int>(boundary)) {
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
