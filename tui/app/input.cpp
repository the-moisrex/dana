#include "../../core/strings.hpp"
#include "../text.hpp"
#include "app.hpp"
#include "detail/chain.hpp"
#include "detail/formatting.hpp"

namespace dana::tui {

    namespace {

        constexpr int kPageScrollRows = 5;

        constexpr auto kEscapeWindow = std::chrono::milliseconds(500);

        // A smooth braille spinner for the status bar. Ten frames keep the
        // motion continuous without the visible jump of the old `|/-\`.
        constexpr std::array<std::string_view, 10> kSpinnerFrames = {"⠋", "⠙", "⠹", "⠸", "⠼", "⠴", "⠦", "⠧", "⠇", "⠏"};

    } // namespace

    bool app::handle_key(key_event const& event) {
        if (event.kind == key_kind::resize) {
            return true;
        }
        // The double-Esc interrupt only counts consecutive presses.
        if (event.kind != key_kind::escape) {
            escape_pending_ = false;
        }
        // Ctrl+Tab / Ctrl+Shift+Tab switch tabs globally. Permission and
        // question overlays belong to the current session, and rename edits
        // the current title, so those keep their own key handling.
        bool const ctrl = (event.mods & mod_ctrl) != 0;
        if (ctrl && (event.kind == key_kind::tab || event.kind == key_kind::backtab) &&
            overlay_ != overlay::permission && overlay_ != overlay::question && overlay_ != overlay::rename)
        {
            if (overlay_ == overlay::sessions) {
                clear_preview();
            }
            overlay_ = overlay::none;
            if (event.kind == key_kind::tab) {
                next_tab();
            } else {
                previous_tab();
            }
            return true;
        }
        if (overlay_ != overlay::none) {
            return handle_overlay_key(event);
        }
        return handle_chat_key(event);
    }

    bool app::handle_chat_key(key_event const& event) {
        bool const ctrl  = (event.mods & mod_ctrl) != 0;
        bool const alt   = (event.mods & mod_alt) != 0;
        bool const shift = (event.mods & mod_shift) != 0;

        // Plain Shift+Tab (the terminal sends `CSI Z`, decoded as `backtab`
        // with no modifier) cycles the active agent.
        if (!ctrl && event.kind == key_kind::backtab) {
            cycle_agent();
            return true;
        }

        if (ctrl) {
            switch (event.ch) {
                case U'p': open_palette(); return true;
                case U'n':
                case U't': new_session(); return true;
                case U'w': close_tab(active_tab_); return true;
                case U'o': open_sessions(); return true;
                case U'm': open_models(); return true;
                case U'r': open_history_search(); return true;
                case U'e': toggle_all_folds(); return true;
                case U'j':
                    // Ctrl+J is the portable newline fallback when the terminal
                    // cannot distinguish Shift+Enter from Enter.
                    composer_.newline();
                    refresh_completions();
                    return true;
                case U'l': clear_active_session(); return true;
                case U'c':
                    // Clear the composer first, then cancel a running turn,
                    // and only quit when there is nothing left to clear.
                    if (!composer_.empty()) {
                        composer_.clear();
                        dismiss_completions();
                        status_ = "input cleared";
                    } else if (busy_ && !session_id_.empty()) {
                        std::string error;
                        (void) client_->cancel(session_id_, error);
                        status_ = "cancelling…";
                    } else {
                        quit_ = true;
                    }
                    return true;
                case U'd': quit_ = true; return true;
                default: break;
            }
        }

        // Mouse wheel scrolls the transcript; a left-button drag selects text
        // and copies it on release. The agent/composer never needs the raw
        // mouse event, so consume it here.
        if (event.kind == key_kind::mouse) {
            auto const& mouse = event.mouse;
            mouse_x_          = mouse.x;
            mouse_y_          = mouse.y;
            if (tab_bar_y_ >= 0 && mouse.y == tab_bar_y_) {
                if (mouse.wheel) {
                    int const max_first = std::max(0, static_cast<int>(tabs_.size()) - 1);
                    tab_first_          = std::clamp(tab_first_ - mouse.wheel_dir, 0, max_first);
                    return true;
                }
                if (mouse.button == 0 && mouse.press && !mouse.motion) {
                    if (plus_begin_ >= 0 && mouse.x >= plus_begin_ && mouse.x < plus_end_) {
                        tab_hits_.clear();
                        new_session();
                        return true;
                    }
                    for (auto const& hit : tab_hits_) {
                        if (mouse.x >= hit.close_begin && mouse.x < hit.close_end) {
                            // Consume the strip geometry: a double-click arrives
                            // as several press events in one read, and the old
                            // hit boxes would close a different tab each time.
                            tab_hits_.clear();
                            close_tab(hit.index);
                            return true;
                        }
                        if (mouse.x >= hit.begin && mouse.x < hit.end) {
                            tab_hits_.clear();
                            activate_tab(hit.index);
                            return true;
                        }
                    }
                }
                return true;
            }
            if (mouse.wheel) {
                int const step = 3;
                scroll_        = std::clamp(scroll_ - mouse.wheel_dir * step, 0, max_scroll_);
                clear_selection();
                return true;
            }
            if (mouse.button == 2 && mouse.press) {
                open_context_menu(mouse.x, mouse.y);
                return true;
            }
            if (mouse.button == 0) {
                if (mouse.motion) {
                    update_selection(mouse.x, mouse.y);
                    if (mouse.x != selection_anchor_x_ || mouse.y != selection_anchor_y_) {
                        pending_fold_ = -1;
                    }
                } else if (mouse.press) {
                    pending_fold_ = -1;
                    // Only the transcript is selectable; a click elsewhere just
                    // drops any old highlight.
                    if (mouse.y >= last_body_top_ && mouse.y < last_body_top_ + last_body_height_) {
                        pending_fold_ = fold_target_at(mouse.y);
                        begin_selection(mouse.x, mouse.y);
                    } else {
                        clear_selection();
                    }
                } else {
                    update_selection(mouse.x, mouse.y);
                    // A click without a drag on a fold header toggles the entry;
                    // a real drag keeps its selection and copies as usual.
                    if (pending_fold_ >= 0 && selection_anchor_x_ == selection_focus_x_ &&
                        selection_anchor_y_ == selection_focus_y_)
                    {
                        toggle_entry(static_cast<std::size_t>(pending_fold_));
                        clear_selection();
                    } else {
                        finish_selection();
                    }
                    pending_fold_ = -1;
                }
            }
            return true;
        }

        // Any key dismisses a finished selection highlight.
        if (has_selection_) {
            clear_selection();
        }

        if (event.kind == key_kind::escape && pending_revert_) {
            dismiss_completions();
            cancel_pending_revert(true);
            escape_pending_ = false;
            status_         = "revert cancelled";
            return true;
        }

        if (ctrl && event.kind == key_kind::home) {
            scroll_ = max_scroll_;
            return true;
        }
        if (ctrl && event.kind == key_kind::end) {
            scroll_ = 0;
            return true;
        }

        // While the completion popup is open it owns the navigation keys.
        if (!completions_.empty()) {
            int const count = static_cast<int>(completions_.size());
            if (event.kind == key_kind::up) {
                completion_index_ = std::max(0, completion_index_ - 1);
                return true;
            }
            if (event.kind == key_kind::down) {
                completion_index_ = std::min(count - 1, completion_index_ + 1);
                return true;
            }
            if (event.kind == key_kind::tab) {
                apply_completion();
                return true;
            }
            if (event.kind == key_kind::escape) {
                dismiss_completions();
                return true;
            }
            if (event.kind == key_kind::enter && !alt && !shift && !ctrl) {
                apply_completion();
                return true;
            }
        }

        int const composer_width = std::max(1, term_->width() - 3);

        switch (event.kind) {
            case key_kind::enter:
                if (alt || shift || ctrl) {
                    composer_.newline();
                    refresh_completions();
                } else {
                    submit();
                }
                return true;
            case key_kind::tab:
                // Tab with no open popup tries to start a completion.
                refresh_completions();
                return true;
            case key_kind::backspace:
                if (alt || ctrl) {
                    (void) composer_.backspace_word();
                } else {
                    (void) composer_.backspace();
                }
                refresh_completions();
                return true;
            case key_kind::del:
                (void) composer_.delete_forward();
                refresh_completions();
                return true;
            case key_kind::left:
                composer_.move_left(ctrl);
                refresh_completions();
                return true;
            case key_kind::right:
                composer_.move_right(ctrl);
                refresh_completions();
                return true;
            case key_kind::home:
                composer_.home();
                refresh_completions();
                return true;
            case key_kind::end:
                composer_.end();
                refresh_completions();
                return true;
            case key_kind::up:
                // On the first visual row Up recalls history; deeper in a
                // multi-line draft it moves the cursor.
                if (composer_.history_active() || composer_.cursor_row_col(composer_width).first == 0) {
                    (void) composer_.history_prev();
                    dismiss_completions();
                } else {
                    composer_.move_up(composer_width);
                    refresh_completions();
                }
                return true;
            case key_kind::down:
                if (composer_.history_active() ||
                    composer_.cursor_row_col(composer_width).first + 1 >= composer_.row_count(composer_width))
                {
                    (void) composer_.history_next();
                    dismiss_completions();
                } else {
                    composer_.move_down(composer_width);
                    refresh_completions();
                }
                return true;
            case key_kind::page_up: scroll_ = std::min(max_scroll_, scroll_ + kPageScrollRows); return true;
            case key_kind::page_down: scroll_ = std::max(0, scroll_ - kPageScrollRows); return true;
            case key_kind::paste:
                if (composer_.empty() && !event.paste.empty() && event.paste.front() == '!') {
                    composer_.insert(detail::bang_to_cli(event.paste));
                } else {
                    composer_.insert(event.paste);
                }
                refresh_completions();
                return true;
            case key_kind::character:
                if (!ctrl) {
                    if (event.ch == U'!' && composer_.empty()) {
                        composer_.insert(".cli ");
                    } else {
                        composer_.insert(encode_utf8(event.ch));
                    }
                    refresh_completions();
                }
                return true;
            case key_kind::escape: {
                dismiss_completions();
                auto const now = std::chrono::steady_clock::now();
                if (escape_pending_ && now - last_escape_ <= kEscapeWindow) {
                    escape_pending_ = false;
                    if (busy_ && !session_id_.empty()) {
                        std::string error;
                        (void) client_->cancel(session_id_, error);
                        status_ = "interrupting…";
                    }
                } else {
                    escape_pending_ = true;
                    last_escape_    = now;
                }
                return true;
            }
            default: return true;
        }
    }

} // namespace dana::tui
