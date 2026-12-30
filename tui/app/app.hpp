#ifndef DANA_TUI_APP_APP_HPP
#define DANA_TUI_APP_APP_HPP

// The TUI's application layer. `handle_key`, `on_update` and friends mutate the
// model; `render` is a pure view over it. No terminal or protocol details leak
// past this header.

#include "../acp/client.hpp"
#include "../screen/screen.hpp"
#include "../terminal/terminal.hpp"
#include "../ui/element.hpp"
#include "../ui/history.hpp"
#include "../ui/input.hpp"
#include "../ui/theme.hpp"
#include "overlays/list.hpp"
#include "types.hpp"

#include <chrono>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace dana::tui {

    struct [[nodiscard]] app {
        app(terminal_session& term, acp::client& client, app_options options);

        bool start(std::string& error);
        bool handle_key(key_event const& event);

        void on_update(acp::update const& update);
        void on_permission(acp::permission_request const& request);
        void on_prompt_done(bool success, std::string const& reason, std::string const& error);
        void on_log(std::string_view text);
        void on_resize();
        void on_agent_exit();

        void render(screen& target, int& cursor_x, int& cursor_y, bool& cursor_visible);

        // True once after the view scrolled; the caller should invalidate the
        // renderer's diff baseline before flushing.
        [[nodiscard]] bool consume_redraw() {
            bool const value = redraw_;
            redraw_          = false;
            return value;
        }

        [[nodiscard]] bool should_quit() const {
            return quit_;
        }

        void shutdown();

      private:
        enum struct [[nodiscard]] overlay : std::uint8_t {
            none,
            palette,
            help,
            permission,
            question,
            sessions,
            models,
            themes,
            context_menu,
            history,
            rename,
            turns,
        };
        enum struct [[nodiscard]] entry_kind : std::uint8_t {
            user,
            assistant,
            output,
            thought,
            tool,
            error,
            info,
            component,
        };

        struct entry {
            entry_kind       kind = entry_kind::info;
            std::string      text;
            std::string      title;
            std::string      status;
            std::string      detail;
            std::string      id;
            std::string      agent;
            std::string      model;
            std::int64_t     duration_ms = -1;
            int              exit_code   = -1;
            acp::token_usage usage;
            bool             expanded = false;
            bool             plain    = false;
            bool             folded   = false;
            // 0-based turn boundary this entry belongs to, or -1 when unknown.
            int turn                  = -1;
            // Structured component node: `{kind, component, actions?}`.
            nlohmann::json component  = nlohmann::json::object();
            std::string    component_id;
        };

        // One open conversation tab. Only the active tab is live in the agent;
        // the others keep their rendered transcript so switching is instant.
        struct tab {
            std::string        session_id;
            std::string        title;
            std::string        agent = "build";
            std::string        model;
            bool               live = false; // the agent currently holds this session
            std::vector<entry> transcript;
            int                scroll         = 0;
            std::int64_t       input_tokens   = 0;
            std::int64_t       output_tokens  = 0;
            std::int64_t       total_tokens   = 0;
            std::int64_t       context_tokens = 0;
            std::int64_t       context_limit  = 0;
        };

        // One painted transcript row: which entry it belongs to, and whether it
        // is the header row that toggles a foldable entry.
        struct line_hit {
            int  entry       = -1;
            bool fold_header = false;
        };

        // Where a tab (and its close button) was painted, so a click can be
        // mapped back to the tab strip. Coordinates are screen columns.
        struct tab_hit {
            int index       = 0;
            int begin       = 0;
            int end         = 0;
            int close_begin = 0;
            int close_end   = 0;
        };

        struct command {
            std::string           label;
            std::string           hint;
            std::function<void()> action;
        };

        // One selectable turn boundary in the revert/fork picker.
        struct turn_mark {
            std::size_t  boundary = 0;
            std::string  text;
            std::int64_t ts   = 0;
            bool         head = false;
        };

        enum struct [[nodiscard]] completion_source : std::uint8_t {
            none,
            command,
            file,
            line,
        };

        struct completion_item {
            std::string label;
            std::string detail;
            std::string insert;
        };

        void register_commands();
        void submit();
        void execute_command(std::string const& label);
        void open_palette();
        void open_help();
        void open_sessions();
        void open_models();
        void open_themes();
        void apply_theme(std::string_view name, bool persist);
        void new_session();
        void load_session(std::string const& identifier);
        void restart_agent(std::string const& model);
        void refresh_sessions();
        // Live preview of the session under the sessions-overlay cursor: its
        // stored messages are rendered in the main transcript behind the overlay.
        void preview_session(std::string const& identifier);
        void clear_preview();

        // Rename the active session. The title is stored through the agent when
        // the session is live, and directly in the state store otherwise.
        void open_rename();
        void commit_rename();

        // Revert/fork the active conversation at a turn boundary. The picker
        // reads the recorded turns from the stored session metadata.
        void open_turns(bool fork_mode);
        void build_turns(screen& target, int width, int height);
        bool handle_turns_key(key_event const& event);
        void perform_revert(std::size_t boundary);
        void perform_fork(std::size_t boundary);
        void cancel_pending_revert(bool restore_draft);
        bool commit_pending_revert();

        // Tabs: each open conversation is a tab. Only the active tab is live in
        // the agent; switching snapshots the current view and restores the target.
        void                             save_active_tab();
        void                             activate_tab(int index);
        void                             open_tab(std::string_view identifier);
        void                             replace_active_tab(std::string_view identifier);
        void                             replace_active_tab_fresh(std::string const& identifier, bool live);
        void                             close_tab(int index);
        void                             next_tab();
        void                             previous_tab();
        void                             persist_workspace();
        void                             restore_workspace();
        [[nodiscard]] static std::string tab_title(tab const& value);
        void                             refresh_models();

        // Agents: the ACP advertises them in `initialize`; Shift+Tab cycles the
        // active one and the header paints its badge in the agent's color.
        void                                  refresh_agents();
        void                                  assign_agent_colors();
        void                                  cycle_agent();
        void                                  select_agent(std::string const& name);
        void                                  apply_agent_from_engine(std::string const& name);
        void                                  update_agent_index();
        [[nodiscard]] acp::agent_entry const* current_agent() const;
        [[nodiscard]] color                   agent_color() const;
        [[nodiscard]] color                   agent_color_for_name(std::string_view name) const;
        [[nodiscard]] std::string             agent_label() const;

        // Refresh the cached git snapshot used by the status bar.
        void refresh_git();

        // Rebuild a transcript from the stored messages. Chain sessions keep
        // their per-turn deltas and distinguish tool output from AI answers;
        // older records without a `kind` are normalized here.
        static void load_session_entries(std::vector<entry>& out, std::string_view identifier, bool chain_mode);
        static void
        restore_tab_usage(tab& value, std::string_view metadata, std::int64_t tokens_input, std::int64_t tokens_output);
        [[nodiscard]] bool conversation_empty() const;

        void add_entry(
          entry_kind  kind,
          std::string text,
          std::string title      = {},
          std::string status     = {},
          std::string identifier = {},
          bool        plain      = false,
          bool        folded     = false);
        entry* find_entry(std::string_view identifier);
        void   clear_transcript();
        void   clear_active_session();

        // Foldable transcript entries: thinking, tool details and `.read` file
        // bodies. The header row is the click target; Ctrl+E toggles them all.
        void              toggle_entry(std::size_t index);
        void              toggle_all_folds();
        [[nodiscard]] int fold_target_at(int screen_y) const;
        [[nodiscard]] int entry_target_at(int screen_y) const;
        [[nodiscard]] int next_turn_index() const;

        void refresh_completions();
        void apply_completion();
        void dismiss_completions();
        void load_files();
        void load_line_completions(std::string_view current, std::vector<std::string> const& prior);
        void build_completions(screen& target, int width, int height, int composer_y);

        // Mouse text selection over the transcript. The anchor/focus are screen
        // coordinates; the last render's body geometry maps them back to the
        // transcript lines for the clipboard copy.
        void                      begin_selection(int pos_x, int pos_y);
        void                      update_selection(int pos_x, int pos_y);
        void                      finish_selection();
        void                      clear_selection();
        void                      copy_selection();
        void                      copy_text(std::string const& text);
        void                      copy_all();
        void                      paint_selection(screen& target) const;
        [[nodiscard]] std::string selected_text() const;
        [[nodiscard]] std::string transcript_text() const;

        // Right-click menu over the transcript.
        void                                                    open_context_menu(int pos_x, int pos_y);
        void                                                    activate_context_item();
        void                                                    build_context(screen& target, int width, int height);
        [[nodiscard]] std::vector<std::pair<std::string, bool>> context_items() const;
        [[nodiscard]] int                                       context_turn() const;

        // Composer history: persisted per directory with usage counts and
        // last-used times, ranked by frecency and searched fuzzily from the
        // Ctrl+R overlay.
        void record_history(std::string const& text);
        void load_history();
        void sync_composer_history();
        void persist_history();
        void open_history_search();
        void refresh_history_matches();
        void apply_history_match();
        void build_history(screen& target, int width, int height);

        [[nodiscard]] std::vector<styled_line> transcript_lines(int width, std::vector<line_hit>* hits = nullptr) const;
        [[nodiscard]] std::vector<styled_line> header_lines(int width);
        [[nodiscard]] std::vector<styled_line> status_lines() const;
        [[nodiscard]] std::vector<styled_line> hint_lines(int width) const;
        [[nodiscard]] std::vector<styled_line> composer_lines(int width) const;
        [[nodiscard]] std::vector<styled_line> script_lines(int width) const;

        bool handle_overlay_key(key_event const& event);
        bool handle_overlay_escape();
        bool handle_palette_key(key_event const& event);
        bool handle_help_key(key_event const& event);
        bool handle_permission_key(key_event const& event);
        bool handle_question_key(key_event const& event);
        bool handle_sessions_key(key_event const& event);
        bool handle_models_key(key_event const& event);
        bool handle_themes_key(key_event const& event);
        bool handle_rename_key(key_event const& event);
        bool handle_context_key(key_event const& event);
        bool handle_history_key(key_event const& event);
        bool handle_chat_key(key_event const& event);

        void build_overlay(screen& target, int width, int height);
        void build_palette(screen& target, int width, int height);
        void build_help(screen& target, int width, int height);
        void build_permission(screen& target, int width, int height);
        void build_question(screen& target, int width, int height);
        void on_question(acp::question_request const& request);
        void answer_question_option(int option_index);
        void advance_question();
        void submit_question();
        void build_sessions(screen& target, int width, int height);
        void build_models(screen& target, int width, int height);
        void build_themes(screen& target, int width, int height);
        void build_rename(screen& target, int width, int height);

        [[nodiscard]] std::vector<command> filtered_commands() const;

        // Borrowed for the app's lifetime; pointers keep the app assignable and
        // make the non-owning contract explicit.
        terminal_session* term_;
        acp::client*      client_;

        // Composer completion state.
        std::size_t completion_start_ = 0;
        std::size_t completion_end_   = 0;

        std::vector<entry>         transcript_;
        std::vector<session_entry> sessions_;
        std::vector<turn_mark>     turn_marks_;
        std::vector<std::string>   models_;
        std::vector<command>       commands_;

        // Sessions-overlay live preview: when active, the main transcript renders
        // this instead of the live conversation.
        std::vector<entry> preview_transcript_;

        std::vector<tab>     tabs_;
        std::vector<tab_hit> tab_hits_;
        int                  plus_begin_ = -1;
        int                  plus_end_   = -1;
        int                  mouse_x_    = -1;
        int                  mouse_y_    = -1;

        std::vector<completion_item> completions_;
        std::vector<std::string>     files_;

        std::vector<std::vector<std::string>> question_selected_;
        std::vector<std::string>              question_custom_;

        std::vector<acp::agent_entry>          agents_;
        std::unordered_map<std::string, color> agent_colors_;

        std::vector<styled_line>   last_transcript_;
        std::vector<line_hit>      last_line_hits_;
        std::vector<std::size_t>   history_matches_;
        std::vector<history_entry> history_entries_;

        // Shared overlay-list scratch: owned dynamic row text plus views and
        // painted lines, reused across frames to avoid per-frame allocations.
        detail::list_state            list_;
        std::vector<std::string>      overlay_labels_;
        std::vector<std::string>      overlay_hints_;
        std::vector<detail::list_row> overlay_rows_;
        std::vector<styled_line>      overlay_lines_;
        std::vector<styled_line>      overlay_header_;
        std::vector<styled_line>      overlay_trailing_;

        std::string preview_id_;
        std::string preview_title_;
        std::string preview_provider_;
        std::string completion_title_;
        std::string palette_query_;
        std::string session_id_;
        std::string session_title_;
        std::string status_;
        std::string log_;
        std::string provider_;
        std::string model_;
        std::string script_;
        std::string agent_ = "build"; // todo: I don't like that this is a string
        std::string history_query_;
        std::string theme_name_           = std::string(default_theme_name());
        std::string theme_before_overlay_ = std::string(default_theme_name());

        // Cumulative token usage and latest context reading for the active tab.
        std::int64_t input_tokens_   = 0;
        std::int64_t output_tokens_  = 0;
        std::int64_t total_tokens_   = 0;
        std::int64_t context_tokens_ = 0;
        std::int64_t context_limit_  = 0;

        // A second Esc within the window interrupts the running turn, like a
        // shell's Ctrl+C. Any other key resets the pending press.
        std::chrono::steady_clock::time_point last_escape_;

        // Streaming chunks are merged by message id, but only within the
        // current prompt: the agent may reuse ids across turns, and stale ids
        // must never pull a new reply into an older transcript entry.
        std::unordered_map<std::string, std::size_t> message_index_;
        std::unordered_map<std::string, std::size_t> thought_index_;

        acp::question_request question_;
        input                 composer_;
        input                 rename_;
        input                 question_input_;

        // Status-bar git badge: a throttled snapshot of the working directory.
        git_status              git_;
        app_options             options_;
        acp::permission_request permission_;

        int active_tab_            = -1;
        int tab_bar_y_             = -1;
        int tab_first_             = 0;
        int completion_index_      = 0;
        int question_index_        = 0;
        int agent_index_           = 0;
        int git_refresh_in_        = 0;
        int scroll_                = 0;
        int last_scroll_           = 0;
        int max_scroll_            = 0;
        int spinner_               = 0;
        int selection_anchor_x_    = 0;
        int selection_anchor_y_    = 0;
        int selection_focus_x_     = 0;
        int selection_focus_y_     = 0;
        int last_body_top_         = 0;
        int last_body_height_      = 0;
        int last_transcript_start_ = 0;
        int pending_fold_          = -1;
        int context_fold_          = -1;
        int context_entry_         = -1;
        int current_turn_          = 0;
        int context_x_             = 0;
        int context_y_             = 0;
        int context_w_             = 0;
        int context_h_             = 0;

        bool preview_active_ = false;
        bool needs_resume_   = false;
        bool turn_fork_      = false;
        bool pending_revert_ = false;

        std::size_t pending_revert_boundary_ = 0;
        std::size_t pending_revert_cursor_   = 0;
        std::string pending_revert_session_;
        std::string pending_revert_draft_;

        completion_source completion_source_ = completion_source::none;

        bool files_loaded_ = false;

        overlay overlay_ = overlay::none;

        bool has_permission_  = false;
        bool has_question_    = false;
        bool question_typing_ = false;
        bool busy_            = false;
        bool quit_            = false;
        bool mouse_           = true;
        bool redraw_          = false;
        bool selecting_       = false;
        bool has_selection_   = false;
        bool escape_pending_  = false;

        theme theme_;
    };

} // namespace dana::tui

#endif // DANA_TUI_APP_APP_HPP
