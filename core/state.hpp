#pragma once

// The single gateway to dana's durable state (dana.db). Every state read/write
// in the code base goes through this module: no other file opens the database,
// builds a state path, or writes a state file. Config and regenerable caches do
// not live here.

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace dana::state {

    // ---- records -----------------------------------------------------------

    struct [[nodiscard]] session_record {
        std::string  id;
        std::string  project_id;
        std::string  parent_id;
        std::string  fork_session_id;
        std::string  fork_boundary;
        std::string  kind; // "cli" | "tui"
        std::string  directory;
        std::string  title;
        std::string  provider;
        std::string  model;
        std::string  agent;
        std::string  metadata; // JSON
        double       cost          = 0;
        std::int64_t tokens_input  = 0;
        std::int64_t tokens_output = 0;
        std::int64_t time_created  = 0;
        std::int64_t time_updated  = 0;
        std::int64_t time_archived = 0;
    };

    struct [[nodiscard]] turn_record {
        std::string  id;
        std::string  session_id;
        std::string  parent_id;
        std::int64_t seq = 0;
        std::int64_t ts  = 0;
        std::string  kind; // "chain" | "chat" | "child"
        std::string  input;
        std::string  output;
        std::string  merge;
        std::string  facts_delta; // JSON {"set":{...},"unset":[...]}
        int          exit_code    = 0;
        bool         incomplete   = false;
        bool         redacted     = false;
        std::size_t  output_bytes = 0;
        std::int64_t time_created = 0;
        std::int64_t time_updated = 0;
        // Run metadata, so a turn is self-describing as a history "run".
        std::string  argv; // JSON array
        std::string  started;
        std::string  cwd;
        std::string  git_root;
        std::int64_t terminal_sid = 0;
        std::string  terminal_tty;
        std::string  terminal_key;
        std::string  agent; // the agent that ran this turn ("plain", "build", …)
        bool         finished = false;
    };

    struct [[nodiscard]] segment_record {
        std::string turn_id;
        std::size_t index = 0;
        std::string name;
        std::string role;
        std::string args; // JSON array
        std::string body; // JSON array
        std::string merge;
        std::string status;
        std::string text;
        std::string input;
        std::string facts_delta; // JSON
        bool        emitted        = false;
        bool        redacted       = false;
        std::size_t original_bytes = 0;
    };

    struct [[nodiscard]] message_record {
        std::string  id;
        std::string  session_id;
        std::string  turn_id;
        std::string  role;
        std::int64_t seq = 0;
        std::string  data; // JSON
        std::int64_t time_created = 0;
        std::int64_t time_updated = 0;
    };

    struct [[nodiscard]] part_record {
        std::string  message_id;
        std::string  session_id;
        std::int64_t ordinal = 0;
        std::string  type;
        std::string  call_id;
        std::string  data; // JSON
        std::int64_t time_created = 0;
        std::int64_t time_updated = 0;
    };

    struct [[nodiscard]] workspace_record {
        std::string              directory;
        std::vector<std::string> open;
        std::string              active;
        std::int64_t             time_updated = 0;
    };

    struct [[nodiscard]] session_summary {
        std::string  id; // todo: does this need to be a string?
        std::string  kind;
        std::string  directory;
        std::string  title;
        std::string  provider;
        std::string  model;
        std::int64_t time_created = 0;
        std::int64_t time_updated = 0;
        std::int64_t turn_count   = 0;
    };

    struct [[nodiscard]] session_filter {
        std::string directory;            // exact match when non-empty
        std::string project_id;
        std::string kind;                 // "cli" | "tui" when non-empty
        bool        include_archived = false;
        std::size_t limit            = 0; // 0 = no limit
    };

    struct [[nodiscard]] turn_filter {
        std::string  session_id;
        std::string  directory;
        std::string  kind;
        std::int64_t since = 0;
        std::size_t  limit = 0;
    };

    // ---- lifecycle ---------------------------------------------------------

    // $PROMPT_STATE_DIR, else $XDG_STATE_HOME/prompt, else
    // ~/.local/state/prompt. Empty when none can be determined.
    [[nodiscard]] std::filesystem::path root();
    [[nodiscard]] std::filesystem::path database_path();

    // Open (creating and migrating as needed). Best effort: a failed open leaves
    // the store unavailable and every later call is a no-op.
    [[nodiscard]] bool open(std::string& error);
    void               close();
    [[nodiscard]] bool available();

    // Run `fn` inside one BEGIN IMMEDIATE transaction (the global write lock).
    // Commits when `fn` returns true, rolls back otherwise.
    [[nodiscard]] bool transaction(std::function<bool()> const& fn, std::string& error);

    // A sortable, collision-resistant id: timestamp + pid + random tail.
    [[nodiscard]] std::string make_id(std::string_view prefix = {});

    [[nodiscard]] std::int64_t now_seconds();

    // ---- sessions ----------------------------------------------------------

    [[nodiscard]] bool                          create_session(session_record const& record, std::string& error);
    [[nodiscard]] bool                          update_session(session_record const& record, std::string& error);
    [[nodiscard]] bool                          remove_session(std::string_view id, std::string& error);
    [[nodiscard]] std::optional<session_record> load_session(std::string_view id, std::string& error);
    [[nodiscard]] std::vector<session_summary>  list_sessions(session_filter const& filter, std::string& error);

    // Set just the title (an empty title clears it).
    [[nodiscard]] bool set_session_title(std::string_view id, std::string_view title, std::string& error);
    // Fill empty titles from the first user message. Best effort and idempotent;
    // called once at TUI start so older sessions get a usable label.
    [[nodiscard]] bool backfill_titles(std::string& error);
    // Delete sessions that have neither messages nor turns. Empty tabs are no
    // longer persisted; this clears rows left by older builds.
    [[nodiscard]] bool remove_empty_sessions(std::string& error);

    // ---- turns -------------------------------------------------------------

    [[nodiscard]] bool                       append_turn(turn_record const& turn, std::string& error);
    [[nodiscard]] bool                       update_turn(turn_record const& turn, std::string& error);
    [[nodiscard]] bool                       remove_turn(std::string_view id, std::string& error);
    [[nodiscard]] std::optional<turn_record> load_turn(std::string_view id, std::string& error);
    [[nodiscard]] std::vector<turn_record>   session_turns(std::string_view session_id, std::string& error);
    [[nodiscard]] std::vector<turn_record>   list_turns(turn_filter const& filter, std::string& error);

    // ---- segments / messages / parts --------------------------------------

    [[nodiscard]] bool                        append_segment(segment_record const& segment, std::string& error);
    [[nodiscard]] std::vector<segment_record> turn_segments(std::string_view turn_id, std::string& error);

    [[nodiscard]] bool                        append_message(message_record const& message, std::string& error);
    [[nodiscard]] std::vector<message_record> session_messages(std::string_view session_id, std::string& error);
    // Replace every message of a session in one transaction (used when a
    // conversation is re-persisted in full).
    [[nodiscard]] bool
    replace_messages(std::string_view session_id, std::vector<message_record> const& messages, std::string& error);

    [[nodiscard]] bool                     append_part(part_record const& part, std::string& error);
    [[nodiscard]] std::vector<part_record> message_parts(std::string_view message_id, std::string& error);

    // ---- facts -------------------------------------------------------------

    // Store the turn's facts delta (JSON {"set":{...},"unset":[...]}).
    [[nodiscard]] bool set_facts_delta(
      std::string_view session_id,
      std::string_view turn_id,
      std::string_view delta_json,
      std::string&     error);
    // The effective facts at `turn_id`, reconstructed by walking the branch.
    [[nodiscard]] std::string facts_at(std::string_view session_id, std::string_view turn_id, std::string& error);

    // ---- workspace / tabs --------------------------------------------------

    [[nodiscard]] std::optional<workspace_record> workspace(std::string_view directory, std::string& error);
    [[nodiscard]] bool                            set_workspace(workspace_record const& record, std::string& error);

    // ---- generic key/value -------------------------------------------------

    [[nodiscard]] std::optional<std::string> kv_get(std::string_view key, std::string& error);
    [[nodiscard]] bool                       kv_set(std::string_view key, std::string_view value, std::string& error);
    [[nodiscard]] bool                       kv_remove(std::string_view key, std::string& error);

    // ---- saved approvals ---------------------------------------------------

    // A project-scoped "always" grant: `(project_id, action, resource)` is
    // unique. `project_id` is the worktree path, so approvals survive restarts
    // and apply to every session in the project.
    struct [[nodiscard]] permission_record {
        std::string  id;
        std::string  project_id;
        std::string  action;
        std::string  resource;
        std::int64_t time_created = 0;
        std::int64_t time_updated = 0;
    };

    [[nodiscard]] std::vector<permission_record> permission_list(std::string_view project_id, std::string& error);
    [[nodiscard]] bool                           permission_save(
      std::string_view project_id,
      std::string_view action,
      std::string_view resource,
      std::string&     error);
    [[nodiscard]] bool permission_remove(
      std::string_view project_id,
      std::string_view action,
      std::string_view resource,
      std::string&     error);
    [[nodiscard]] bool permission_clear(std::string_view project_id, std::string& error);

    // ---- stashes -----------------------------------------------------------

    struct [[nodiscard]] stash_record {
        std::string  id;
        std::string  name;
        std::string  scope;
        std::string  directory;
        std::string  data; // JSON
        std::int64_t time_created = 0;
        std::int64_t time_updated = 0;
    };

    [[nodiscard]] bool stash_put(stash_record const& record, std::string& error);
    [[nodiscard]] std::optional<stash_record>
    stash_get(std::string_view scope, std::string_view name, std::string& error);
    [[nodiscard]] std::vector<stash_record> stash_list(std::string_view scope, std::string& error);
    [[nodiscard]] bool stash_remove(std::string_view scope, std::string_view name, std::string& error);
    // Atomically read-modify-write one stash inside the global write lock. `fn`
    // receives the current data (nullptr when the row is absent) and returns the
    // new data, or nullopt to leave the row untouched.
    [[nodiscard]] bool stash_update(
      std::string_view                                                     scope,
      std::string_view                                                     name,
      std::string_view                                                     directory,
      std::function<std::optional<std::string>(std::string const*)> const& fn,
      std::string&                                                         error);

    // ---- AI conversation state --------------------------------------------

    [[nodiscard]] std::optional<std::string>
    ai_get(std::string_view provider, std::string_view scope, std::string_view kind, std::string& error);
    [[nodiscard]] bool ai_set(
      std::string_view provider,
      std::string_view scope,
      std::string_view kind,
      std::string_view data,
      std::string&     error);
    [[nodiscard]] bool
    ai_remove(std::string_view provider, std::string_view scope, std::string_view kind, std::string& error);

    // ---- maintenance -------------------------------------------------------

    // Delete sessions updated before `cutoff` (0 = no time limit), keeping the
    // newest `keep` sessions. Best effort.
    [[nodiscard]] bool purge(std::int64_t cutoff, std::size_t keep, std::string& error);
    [[nodiscard]] bool vacuum(std::string& error);

} // namespace dana::state
