#include "../app.hpp"

namespace dana::tui {

    bool app::handle_overlay_escape() {
        if (overlay_ == overlay::question && question_typing_) {
            question_typing_ = false;
            question_input_.clear();
            return true;
        }
        if (overlay_ == overlay::permission && has_permission_) {
            client_->respond_permission(permission_.id, "reject-once");
            has_permission_ = false;
        }
        if (overlay_ == overlay::question && has_question_) {
            client_->cancel_question(question_.id);
            has_question_ = false;
        }
        if (overlay_ == overlay::themes) {
            apply_theme(theme_before_overlay_, false);
        }
        clear_preview();
        overlay_ = overlay::none;
        return true;
    }

    bool app::handle_overlay_key(key_event const& event) {
        if (event.kind == key_kind::escape) {
            return handle_overlay_escape();
        }

        switch (overlay_) {
            case overlay::none: return false;
            case overlay::palette: return handle_palette_key(event);
            case overlay::help: return handle_help_key(event);
            case overlay::permission: return handle_permission_key(event);
            case overlay::question: return handle_question_key(event);
            case overlay::sessions: return handle_sessions_key(event);
            case overlay::models: return handle_models_key(event);
            case overlay::themes: return handle_themes_key(event);
            case overlay::context_menu: return handle_context_key(event);
            case overlay::history: return handle_history_key(event);
            case overlay::rename: return handle_rename_key(event);
            case overlay::turns: return handle_turns_key(event);
        }
        return false;
    }

    void app::build_overlay(screen& target, int width, int height) {
        switch (overlay_) {
            case overlay::palette: build_palette(target, width, height); return;
            case overlay::help: build_help(target, width, height); return;
            case overlay::permission: build_permission(target, width, height); return;
            case overlay::question: build_question(target, width, height); return;
            case overlay::sessions: build_sessions(target, width, height); return;
            case overlay::models: build_models(target, width, height); return;
            case overlay::themes: build_themes(target, width, height); return;
            case overlay::rename: build_rename(target, width, height); return;
            case overlay::context_menu: build_context(target, width, height); return;
            case overlay::history: build_history(target, width, height); return;
            case overlay::turns: build_turns(target, width, height); return;
            case overlay::none: return;
        }
    }

} // namespace dana::tui
