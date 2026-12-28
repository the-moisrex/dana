#include "../../core/state.hpp"
#include "../../core/strings.hpp"
#include "../text.hpp"
#include "../ui/fuzzy.hpp"
#include "app.hpp"
#include "detail/chain.hpp"
#include "detail/formatting.hpp"

namespace dana::tui {

    void app::register_commands() {
        commands_.push_back(command{
          .label = "New session",
          .hint  = "Ctrl+N",
          .action =
            [this] {
                new_session();
            },
        });
        commands_.push_back(command{
          .label = "Close session",
          .hint  = "Ctrl+W",
          .action =
            [this] {
                close_tab(active_tab_);
            },
        });
        commands_.push_back(command{
          .label = "Next tab",
          .hint  = "Ctrl+Tab",
          .action =
            [this] {
                next_tab();
            },
        });
        commands_.push_back(command{
          .label = "Previous tab",
          .hint  = "Ctrl+Shift+Tab",
          .action =
            [this] {
                previous_tab();
            },
        });
        commands_.push_back(command{
          .label = "Sessions",
          .hint  = "Ctrl+O",
          .action =
            [this] {
                open_sessions();
            },
        });
        commands_.push_back(command{
          .label = "Rename session",
          .hint  = "edit title",
          .action =
            [this] {
                open_rename();
            },
        });
        commands_.push_back(command{
          .label = "Revert to turn",
          .hint  = "go back before a message",
          .action =
            [this] {
                open_turns(false);
            },
        });
        commands_.push_back(command{
          .label = "Fork from turn",
          .hint  = "branch into a new session",
          .action =
            [this] {
                open_turns(true);
            },
        });
        commands_.push_back(command{
          .label = "Model",
          .hint  = "Ctrl+M",
          .action =
            [this] {
                open_models();
            },
        });
        commands_.push_back(command{
          .label = "Agent",
          .hint  = "Shift+Tab",
          .action =
            [this] {
                cycle_agent();
            },
        });
        commands_.push_back(command{
          .label = "Theme",
          .hint  = "choose color theme",
          .action =
            [this] {
                open_themes();
            },
        });
        commands_.push_back(command{
          .label = "Help",
          .hint  = "?",
          .action =
            [this] {
                open_help();
            },
        });
        commands_.push_back(command{
          .label = "Clear transcript",
          .hint  = "Ctrl+L",
          .action =
            [this] {
                // Clearing is durable: reset the agent's chain state and
                // drop the stored session so reopening the TUI starts clean.
                clear_active_session();
            },
        });
        commands_.push_back(command{
          .label = "Toggle folds",
          .hint  = "Ctrl+E",
          .action =
            [this] {
                toggle_all_folds();
            },
        });
        commands_.push_back(command{
          .label = "Cancel turn",
          .hint  = "Ctrl+C / Esc Esc",
          .action =
            [this] {
                if (busy_ && !session_id_.empty()) {
                    std::string error;
                    (void) client_->cancel(session_id_, error);
                }
            },
        });
        commands_.push_back(command{
          .label = "Mouse capture",
          .hint  = "wheel + drag-select",
          .action =
            [this] {
                mouse_ = !mouse_;
                term_->set_mouse(mouse_);
                status_ = mouse_ ? "mouse capture on · wheel scrolls, drag selects + copies"
                                 : "mouse capture off · native selection works";
            },
        });
        commands_.push_back(command{
          .label = "Quit",
          .hint  = "Ctrl+D",
          .action =
            [this] {
                quit_ = true;
            },
        });
    }

    void app::submit() {
        if (busy_) {
            return;
        }
        std::string text = detail::bang_to_cli(composer_.text());
        if (dana::text::trim_view(text).empty()) {
            return;
        }

        // A leading `/slug` runs a palette command instead of prompting the
        // agent. Autocomplete inserts exactly this form, so Tab+Enter works.
        if (text.front() == '/') {
            std::string const slug = detail::command_slug(dana::text::trim_view(text.substr(1)));
            for (auto const& item : commands_) {
                if (detail::command_slug(item.label) == slug) {
                    if (pending_revert_) {
                        cancel_pending_revert(false);
                    }
                    record_history(text);
                    composer_.clear();
                    dismiss_completions();
                    scroll_ = 0;
                    execute_command(item.label);
                    return;
                }
            }
        }

        if (pending_revert_) {
            if (pending_revert_session_ != session_id_) {
                cancel_pending_revert(false);
            } else if (!commit_pending_revert()) {
                return;
            }
        }

        record_history(text);
        composer_.clear();
        dismiss_completions();
        scroll_ = 0;

        // A new prompt starts a new timeline segment: never merge its chunks
        // into an entry from an earlier turn.
        message_index_.clear();
        thought_index_.clear();

        // The "New session." placeholder belongs to an unused tab; the first
        // real submission replaces it with the conversation itself.
        std::erase_if(transcript_, [](entry const& item) {
            return item.kind == entry_kind::info && item.text == "New session.";
        });

        // Give an untitled session a deterministic title from its first real
        // submission, so the tab strip and list are useful immediately. A
        // `.note` wrapper is stripped from the displayed user message.
        std::string display_text = text;
        if (auto const note = detail::note_content(text); note.has_value()) {
            display_text = *note;
        }
        if (session_title_.empty()) {
            session_title_ = text::title_from_input(display_text);
            if (!session_title_.empty() && active_tab_ >= 0 && std::cmp_less(active_tab_, tabs_.size())) {
                tabs_.at(static_cast<std::size_t>(active_tab_)).title = session_title_;
            }
        }

        current_turn_ = next_turn_index();
        add_entry(entry_kind::user, display_text);
        transcript_.back().turn = current_turn_;

        if (session_id_.empty()) {
            add_entry(entry_kind::error, "No active session.");
            return;
        }

        std::string error;
        if (needs_resume_) {
            if (!client_->resume_session(session_id_, options_.cwd, error, agent_)) {
                add_entry(entry_kind::error, error);
                return;
            }
            needs_resume_ = false;
            if (active_tab_ >= 0 && std::cmp_less(active_tab_, tabs_.size())) {
                tabs_.at(static_cast<std::size_t>(active_tab_)).live = true;
            }
        }
        if (!client_->send_prompt(session_id_, text, error)) {
            add_entry(entry_kind::error, error);
            return;
        }
        busy_   = true;
        status_ = "thinking…";
    }

    void app::execute_command(std::string const& label) {
        for (auto const& item : commands_) {
            if (item.label == label) {
                if (item.action) {
                    item.action();
                }
                return;
            }
        }
    }

    std::vector<app::command> app::filtered_commands() const {
        std::vector<std::pair<int, command const*>> ranked;
        for (auto const& item : commands_) {
            auto const result = fuzzy_match(item.label, palette_query_);
            if (result.matched) {
                ranked.emplace_back(result.score, &item);
            }
        }
        std::ranges::sort(ranked, [](auto const& lhs, auto const& rhs) {
            return lhs.first > rhs.first;
        });
        std::vector<command> out;
        out.reserve(ranked.size());
        for (auto const& [score, item] : ranked) {
            (void) score;
            out.push_back(*item);
        }
        return out;
    }

} // namespace dana::tui
