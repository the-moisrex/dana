#include "app.hpp"

#include "../../core/state.hpp"
#include "../text.hpp"
#include "detail/formatting.hpp"

namespace dana::tui {

    namespace {

        constexpr std::string_view kThemeStorageKey = "tui.theme.v1";

    } // namespace

    app::app(terminal_session& term, acp::client& client, app_options options)
      : term_(&term),
        client_(&client),
        options_(std::move(options)),
        theme_(make_theme()) {
        provider_ = options_.provider;
        model_    = options_.model;
        agent_    = options_.agent;
        if (!options_.theme.empty() && has_theme(options_.theme)) {
            theme_name_ = options_.theme;
        }
        theme_  = make_theme(theme_name_);
        // Seed the agent list so the selector works before `initialize` (and in
        // tests, which construct the app without spawning the engine). The ACP
        // replaces this with its registry in `start`.
        agents_ = {
          {.name = "plain", .title = "plain",                      .description = "One turn, no tools"},
          { .name = "plan",  .title = "plan",                .description = "Read-only planning agent"},
          {.name = "build", .title = "build", .description = "Full coding agent with read/write tools"},
        };
        update_agent_index();
        assign_agent_colors();
        register_commands();
    }

    bool app::start(std::string& error) {
        // The engine advertises its agents in `initialize`; pick them up before
        // the first render so Shift+Tab cycles the real registry.
        refresh_agents();

        // Command history is derived from the stored turns, so there is no
        // separate history file to load or save.
        load_history();

        // A --theme flag wins over the persisted selection; otherwise restore
        // the last theme picked live in the Theme overlay.
        if (options_.theme.empty()) {
            std::string theme_error;
            auto const  stored = state::kv_get(kThemeStorageKey, theme_error);
            if (stored && has_theme(*stored)) {
                theme_name_ = *stored;
                theme_      = make_theme(theme_name_);
            }
        }

        // Older sessions predate deterministic titles; derive them from the
        // first stored user message once at startup.
        std::string title_error;
        (void) state::backfill_titles(title_error);
        (void) state::remove_empty_sessions(title_error);

        client_->set_on_update([this](acp::update const& update) {
            on_update(update);
        });
        client_->set_on_permission([this](acp::permission_request const& request) {
            on_permission(request);
        });
        client_->set_on_question([this](acp::question_request const& request) {
            on_question(request);
        });
        client_->set_on_prompt_done([this](bool success, std::string const& reason, std::string const& message) {
            on_prompt_done(success, reason, message);
        });
        client_->set_on_log([this](std::string_view text) {
            on_log(text);
        });

        restore_workspace();
        if (tabs_.empty()) {
            std::string resolved_model;
            auto const  identifier = client_->new_session(options_.cwd, error, agent_, &resolved_model, true);
            if (!identifier) {
                add_entry(entry_kind::error, error);
                status_ = "no session";
                return true;
            }
            if (!provider_.empty() && !resolved_model.empty()) {
                model_ = resolved_model;
            }
            session_id_ = *identifier;
            session_title_.clear();
            tab value;
            value.session_id = *identifier;
            value.agent      = agent_;
            value.model      = model_;
            value.live       = true;
            tabs_.push_back(std::move(value));
            active_tab_   = 0;
            needs_resume_ = false;
            persist_workspace();
        }

        // Mouse reporting drives wheel scrolling and in-app drag selection; the
        // palette can turn capture off to fall back to the terminal's own
        // selection.
        term_->set_mouse(mouse_);

        add_entry(entry_kind::info, "");
        status_.clear();
        return true;
    }

    void app::shutdown() {
        if (session_id_.empty()) {
            return;
        }
        std::string error;
        if (busy_) {
            // The agent is inside a prompt request and cannot answer
            // `session/close` until the turn finishes. Ask it to cancel and let
            // `client::stop` reap the process instead of blocking the exit.
            (void) client_->cancel(session_id_, error);
            return;
        }
        (void) client_->close_session(session_id_, error);
    }

    void app::seed_demo() {
        add_entry(entry_kind::info, "Dana TUI — snapshot mode.");
        add_entry(entry_kind::user, "Show me how the transcript renders.");
        add_entry(
          entry_kind::assistant,
          "# Markdown\n"
          "Here is a **styled** answer with `inline code`, a [link](https://example.com), and a list:\n"
          "- first item\n"
          "- second item\n"
          "1. ordered\n"
          "- [x] done\n"
          "> quoted text\n"
          "\n"
          "| name | value |\n"
          "| --- | ---: |\n"
          "| alpha | 1 |\n"
          "| beta | 2 |\n"
          "\n"
          "```cpp\n"
          "int main() { return 0; }\n"
          "```\n"
          "The renderer wraps long lines, dims reasoning, and keeps tool calls compact.");
        add_entry(entry_kind::tool, {}, "read app/prompt/main.cpp", "completed", "demo-tool");
        add_entry(entry_kind::output,
                  "acp\tConnect to an external ACP agent, run a prompt, and stream its updates.\n"
                  "agents\tFind and embed agent instruction files from the Git root.\n"
                  "\n2 prompts\n");
        add_entry(entry_kind::thought, "Considering the layout before drawing it.");
        status_ = "ready";
    }

} // namespace dana::tui
