#include "state.hpp"

#include "../runtime/title.hpp"
#include "env.hpp"
#include "strings.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <ctime>
#include <format>
#include <initializer_list>
#include <mutex>
#include <nlohmann/json.hpp>
#include <ranges>
#include <sqlite3.h>
#include <string>
#include <system_error>
#include <unistd.h>
#include <utility>

namespace dana::state {

    namespace {

        using nlohmann::json;

        std::recursive_mutex g_mutex;
        sqlite3*             g_db     = nullptr;
        bool                 g_opened = false;
        bool                 g_tx     = false;
        std::string          g_path;

        std::string sqlite_error() {
            return g_db == nullptr ? std::string{"sqlite: not open"} : std::string{sqlite3_errmsg(g_db)};
        }

        bool exec_locked(std::string_view sql) {
            if (g_db == nullptr) {
                return false;
            }
            char*     message = nullptr;
            int const rc      = sqlite3_exec(g_db, std::string(sql).c_str(), nullptr, nullptr, &message);
            if (message != nullptr) {
                sqlite3_free(message);
            }
            return rc == SQLITE_OK;
        }

        struct statement {
            sqlite3_stmt* ptr = nullptr;

            statement()                            = default;
            statement(statement const&)            = delete;
            statement& operator=(statement const&) = delete;
            statement(statement&&)                 = delete;
            statement& operator=(statement&&)      = delete;

            ~statement() {
                if (ptr != nullptr) {
                    sqlite3_finalize(ptr);
                }
            }

            [[nodiscard]] bool prepare(std::string_view sql) {
                return g_db != nullptr &&
                       sqlite3_prepare_v2(g_db, sql.data(), static_cast<int>(sql.size()), &ptr, nullptr) == SQLITE_OK;
            }

            [[nodiscard]] bool step() const {
                return sqlite3_step(ptr) == SQLITE_ROW;
            }

            [[nodiscard]] bool done() const {
                return sqlite3_step(ptr) == SQLITE_DONE;
            }
        };

        void bind_text(sqlite3_stmt* stmt, int index, std::string_view value) {
            sqlite3_bind_text(stmt, index, value.data(), static_cast<int>(value.size()), SQLITE_TRANSIENT);
        }

        // Nullable text: an empty value becomes SQL NULL, which the foreign keys
        // on parent/fork columns require (an empty string is not a valid id).
        void bind_opt_text(sqlite3_stmt* stmt, int index, std::string_view value) {
            if (value.empty()) {
                sqlite3_bind_null(stmt, index);
            } else {
                bind_text(stmt, index, value);
            }
        }

        void bind_int(sqlite3_stmt* stmt, int index, std::int64_t value) {
            sqlite3_bind_int64(stmt, index, value);
        }

        std::string column_text(sqlite3_stmt* stmt, int index) {
            auto const* text = sqlite3_column_text(stmt, index);
            if (text == nullptr) {
                return {};
            }
            return {reinterpret_cast<char const*>(text), static_cast<std::size_t>(sqlite3_column_bytes(stmt, index))};
        }

        std::int64_t column_int(sqlite3_stmt* stmt, int index) {
            return sqlite3_column_int64(stmt, index);
        }

        bool ensure_open_locked(std::string& error) {
            auto const wanted = database_path().string();
            if (g_opened && g_db != nullptr && g_path != wanted) {
                // The state root changed (tests, a re-exec with a different
                // PROMPT_STATE_DIR): drop the old connection and reopen.
                close();
            }
            if (g_opened && g_db != nullptr) {
                return true;
            }
            // Lazy open: callers never have to open the store explicitly. `open`
            // re-locks the recursive mutex, which is safe here.
            return open(error);
        }

        bool begin_locked(std::string& error) {
            if (g_tx) {
                return true;
            }
            if (!exec_locked("BEGIN IMMEDIATE")) {
                error = "state: could not begin a transaction: " + sqlite_error();
                return false;
            }
            g_tx = true;
            return true;
        }

        bool finish_locked(bool ok, std::string& error) {
            if (!g_tx) {
                return ok;
            }
            g_tx = false;
            if (!exec_locked(ok ? "COMMIT" : "ROLLBACK")) {
                error = "state: could not finish a transaction: " + sqlite_error();
                return false;
            }
            return ok;
        }

        template <typename Fn>
        bool with_write(Fn&& fn, std::string& error) {
            std::scoped_lock const lock(g_mutex);
            if (!ensure_open_locked(error) || !begin_locked(error)) {
                return false;
            }
            bool const ok = std::forward<Fn>(fn)();
            if (!ok && error.empty()) {
                error = "state: write failed: " + sqlite_error();
            }
            return finish_locked(ok, error);
        }

        template <typename Fn>
        bool with_read(Fn&& fn, std::string& error) {
            std::scoped_lock const lock(g_mutex);
            return ensure_open_locked(error) && std::forward<Fn>(fn)();
        }

        // ---- time / ids ----------------------------------------------------

        std::string base36(unsigned value) {
            static constexpr std::string_view digits = "0123456789abcdefghijklmnopqrstuvwxyz";
            std::string                       out(2, '0');
            out[1] = digits[value % 36];
            out[0] = digits[(value / 36) % 36];
            return out;
        }

        std::int64_t now_millis() {
            return std::chrono::duration_cast<std::chrono::milliseconds>(
                     std::chrono::system_clock::now().time_since_epoch())
              .count();
        }

        std::string make_timestamp_id(std::string_view prefix) {
            auto const now = std::chrono::system_clock::now();
            auto const t   = std::chrono::system_clock::to_time_t(now);
            std::tm    local{};
            localtime_r(&t, &local);

            std::array<char, 32> stamp{};
            (void) std::strftime(stamp.data(), stamp.size(), "%Y%m%d-%H%M%S", &local);

            auto const                   millis = static_cast<unsigned>(now_millis() % 1000);
            static std::atomic<unsigned> counter{0};
            auto const                   tail =
              static_cast<unsigned long>(::getpid()) ^ (static_cast<unsigned long>(counter.fetch_add(1)) * 40'503UL) ^
              (static_cast<unsigned long>(millis) * 2'654'435'761UL);

            std::string out(prefix);
            out += stamp.data();
            out += "-t";
            out += base36(millis);
            out += std::format("-{:04x}", tail & 0xffffU);
            return out;
        }

        // ---- schema --------------------------------------------------------

        constexpr std::string_view kSchemaV1 = R"SQL(
CREATE TABLE IF NOT EXISTS migration (
  id TEXT PRIMARY KEY,
  time_completed INTEGER NOT NULL
);

CREATE TABLE IF NOT EXISTS project (
  id TEXT PRIMARY KEY,
  worktree TEXT NOT NULL,
  vcs TEXT,
  name TEXT,
  time_created INTEGER NOT NULL,
  time_updated INTEGER NOT NULL,
  time_archived INTEGER
);

CREATE TABLE IF NOT EXISTS project_directory (
  project_id TEXT NOT NULL REFERENCES project(id) ON DELETE CASCADE,
  directory TEXT NOT NULL,
  strategy TEXT,
  time_created INTEGER NOT NULL,
  PRIMARY KEY (project_id, directory)
);

CREATE TABLE IF NOT EXISTS session (
  id TEXT PRIMARY KEY,
  project_id TEXT NOT NULL REFERENCES project(id) ON DELETE CASCADE,
  parent_id TEXT REFERENCES session(id),
  fork_session_id TEXT REFERENCES session(id),
  fork_boundary TEXT,
  kind TEXT NOT NULL,
  directory TEXT NOT NULL,
  title TEXT,
  provider TEXT,
  model TEXT,
  agent TEXT,
  metadata TEXT,
  cost REAL DEFAULT 0 NOT NULL,
  tokens_input INTEGER DEFAULT 0 NOT NULL,
  tokens_output INTEGER DEFAULT 0 NOT NULL,
  time_created INTEGER NOT NULL,
  time_updated INTEGER NOT NULL,
  time_archived INTEGER
);
CREATE INDEX IF NOT EXISTS session_project_time   ON session(project_id, time_updated DESC);
CREATE INDEX IF NOT EXISTS session_directory_time ON session(directory, time_updated DESC);
CREATE INDEX IF NOT EXISTS session_parent         ON session(parent_id);

CREATE TABLE IF NOT EXISTS turn (
  id TEXT PRIMARY KEY,
  session_id TEXT NOT NULL REFERENCES session(id) ON DELETE CASCADE,
  parent_id TEXT REFERENCES turn(id),
  seq INTEGER NOT NULL,
  ts INTEGER NOT NULL,
  kind TEXT NOT NULL,
  input TEXT,
  output TEXT,
  merge TEXT,
  facts_delta TEXT,
  exit INTEGER,
  incomplete INTEGER DEFAULT 0 NOT NULL,
  redacted INTEGER DEFAULT 0 NOT NULL,
  output_bytes INTEGER DEFAULT 0 NOT NULL,
  time_created INTEGER NOT NULL,
  time_updated INTEGER NOT NULL,
  argv TEXT,
  started TEXT,
  cwd TEXT,
  git_root TEXT,
  terminal_sid INTEGER DEFAULT 0 NOT NULL,
  terminal_tty TEXT,
  terminal_key TEXT,
  agent TEXT DEFAULT '' NOT NULL,
  finished INTEGER DEFAULT 0 NOT NULL,
  UNIQUE (session_id, seq)
);
CREATE INDEX IF NOT EXISTS turn_session_seq ON turn(session_id, seq);
CREATE INDEX IF NOT EXISTS turn_ts          ON turn(ts DESC);
CREATE INDEX IF NOT EXISTS turn_parent      ON turn(parent_id);

CREATE TABLE IF NOT EXISTS branch (
  session_id TEXT NOT NULL REFERENCES session(id) ON DELETE CASCADE,
  name TEXT NOT NULL,
  head_turn_id TEXT REFERENCES turn(id),
  time_created INTEGER NOT NULL,
  time_updated INTEGER NOT NULL,
  PRIMARY KEY (session_id, name)
);

CREATE TABLE IF NOT EXISTS segment (
  turn_id TEXT NOT NULL REFERENCES turn(id) ON DELETE CASCADE,
  idx INTEGER NOT NULL,
  name TEXT,
  role TEXT,
  args TEXT,
  body TEXT,
  merge TEXT,
  status TEXT,
  text TEXT,
  input TEXT,
  emitted INTEGER DEFAULT 0 NOT NULL,
  redacted INTEGER DEFAULT 0 NOT NULL,
  original_bytes INTEGER DEFAULT 0 NOT NULL,
  facts_delta TEXT,
  PRIMARY KEY (turn_id, idx)
);

CREATE TABLE IF NOT EXISTS message (
  id TEXT PRIMARY KEY,
  session_id TEXT NOT NULL REFERENCES session(id) ON DELETE CASCADE,
  turn_id TEXT REFERENCES turn(id),
  role TEXT NOT NULL,
  seq INTEGER NOT NULL,
  data TEXT NOT NULL,
  time_created INTEGER NOT NULL,
  time_updated INTEGER NOT NULL,
  UNIQUE (session_id, seq)
);
CREATE INDEX IF NOT EXISTS message_session_seq ON message(session_id, seq);
CREATE INDEX IF NOT EXISTS message_turn        ON message(turn_id);

CREATE TABLE IF NOT EXISTS part (
  message_id TEXT NOT NULL REFERENCES message(id) ON DELETE CASCADE,
  session_id TEXT NOT NULL REFERENCES session(id) ON DELETE CASCADE,
  ordinal INTEGER NOT NULL,
  type TEXT NOT NULL,
  call_id TEXT,
  data TEXT NOT NULL,
  time_created INTEGER NOT NULL,
  time_updated INTEGER NOT NULL,
  PRIMARY KEY (message_id, ordinal)
);

CREATE TABLE IF NOT EXISTS facts_entry (
  session_id TEXT NOT NULL REFERENCES session(id) ON DELETE CASCADE,
  turn_id TEXT NOT NULL REFERENCES turn(id) ON DELETE CASCADE,
  key TEXT NOT NULL,
  value TEXT,
  removed INTEGER DEFAULT 0 NOT NULL,
  time_created INTEGER NOT NULL,
  PRIMARY KEY (turn_id, key)
);

CREATE TABLE IF NOT EXISTS facts_state (
  session_id TEXT PRIMARY KEY REFERENCES session(id) ON DELETE CASCADE,
  epoch_start INTEGER NOT NULL,
  through_seq INTEGER NOT NULL,
  initial_values TEXT NOT NULL,
  current_values TEXT NOT NULL
);

CREATE TABLE IF NOT EXISTS blob (
  hash TEXT PRIMARY KEY,
  mime TEXT NOT NULL,
  bytes INTEGER NOT NULL,
  data BLOB NOT NULL,
  time_created INTEGER NOT NULL
);

CREATE TABLE IF NOT EXISTS blob_ref (
  session_id TEXT NOT NULL REFERENCES session(id) ON DELETE CASCADE,
  turn_id TEXT,
  hash TEXT NOT NULL REFERENCES blob(hash) ON DELETE CASCADE,
  seq INTEGER NOT NULL,
  PRIMARY KEY (session_id, hash, seq)
);

CREATE TABLE IF NOT EXISTS stash (
  id TEXT PRIMARY KEY,
  name TEXT NOT NULL,
  scope TEXT,
  directory TEXT,
  data TEXT NOT NULL,
  time_created INTEGER NOT NULL,
  time_updated INTEGER NOT NULL,
  UNIQUE (scope, name)
);

CREATE TABLE IF NOT EXISTS workspace (
  directory TEXT PRIMARY KEY,
  open TEXT NOT NULL,
  active TEXT,
  time_updated INTEGER NOT NULL
);

CREATE TABLE IF NOT EXISTS kv (
  key TEXT PRIMARY KEY,
  value TEXT NOT NULL,
  time_created INTEGER NOT NULL,
  time_updated INTEGER NOT NULL
);

CREATE TABLE IF NOT EXISTS permission (
  id TEXT PRIMARY KEY,
  project_id TEXT NOT NULL,
  action TEXT NOT NULL,
  resource TEXT NOT NULL,
  time_created INTEGER NOT NULL,
  time_updated INTEGER NOT NULL,
  UNIQUE (project_id, action, resource)
);
CREATE INDEX IF NOT EXISTS permission_project_action ON permission(project_id, action);
)SQL";

        bool table_column_exists(std::string_view table, std::string_view column) {
            statement info;
            if (!info.prepare("PRAGMA table_info(" + std::string(table) + ")")) {
                return false;
            }
            while (info.step()) {
                if (column_text(info.ptr, 1) == column) {
                    return true;
                }
            }
            return false;
        }

        bool drop_column_if_exists(std::string_view table, std::string_view column, std::string& error) {
            if (!table_column_exists(table, column)) {
                return true;
            }
            if (!exec_locked("ALTER TABLE " + std::string(table) + " DROP COLUMN " + std::string(column))) {
                error =
                  "state: could not drop " + std::string(table) + "." + std::string(column) + ": " + sqlite_error();
                return false;
            }
            return true;
        }

        bool table_exists(std::string_view name) {
            statement exists;
            if (!exists.prepare("SELECT 1 FROM sqlite_master WHERE type = 'table' AND name = ?")) {
                return false;
            }
            bind_text(exists.ptr, 1, name);
            return exists.step();
        }

        bool migrate_locked(std::string& error) {
            std::int64_t version_value = 0;
            {
                statement version;
                if (!version.prepare("PRAGMA user_version") || !version.step()) {
                    error = "state: could not read the schema version: " + sqlite_error();
                    return false;
                }
                version_value = column_int(version.ptr, 0);
            }
            if (version_value < 1) {
                if (!exec_locked(kSchemaV1)) {
                    error = "state: could not create the schema: " + sqlite_error();
                    return false;
                }
                if (!exec_locked("PRAGMA user_version = 1")) {
                    error = "state: could not record the schema version: " + sqlite_error();
                    return false;
                }
            }
            if (version_value < 2) {
                // Idempotent: a fresh schema already has the column, so a
                // duplicate-column error is expected and ignored.
                (void) exec_locked("ALTER TABLE turn ADD COLUMN agent TEXT NOT NULL DEFAULT ''");
                if (!exec_locked("PRAGMA user_version = 2")) {
                    error = "state: could not record the schema version: " + sqlite_error();
                    return false;
                }
            }
            if (version_value < 3) {
                // Project-scoped saved approvals. `project_id` is the worktree
                // path, deliberately not a foreign key: a permission may be
                // recorded before a session exists.
                if (!exec_locked(
                      "CREATE TABLE IF NOT EXISTS permission ("
                      "id TEXT PRIMARY KEY, project_id TEXT NOT NULL, action TEXT NOT NULL, "
                      "resource TEXT NOT NULL, time_created INTEGER NOT NULL, time_updated INTEGER NOT NULL, "
                      "UNIQUE (project_id, action, resource));"
                      "CREATE INDEX IF NOT EXISTS permission_project_action ON permission(project_id, action);"))
                {
                    error = "state: could not create the permission table: " + sqlite_error();
                    return false;
                }
                if (!exec_locked("PRAGMA user_version = 3")) {
                    error = "state: could not record the schema version: " + sqlite_error();
                    return false;
                }
            }
            if (version_value < 4) {
                // Saved AI conversations move from their own table into the
                // unified session/message store. Seed the default project first
                // so migrated sessions satisfy the foreign key.
                if (!exec_locked("INSERT OR IGNORE INTO project(id, worktree, vcs, name, time_created, time_updated) "
                                 "VALUES ('default', '', NULL, 'default', 0, 0)"))
                {
                    error = "state: could not seed the default project: " + sqlite_error();
                    return false;
                }
                bool has_table = false;
                {
                    statement exists;
                    if (
                      exists.prepare("SELECT 1 FROM sqlite_master WHERE type = 'table' AND name = 'ai_conversation'") &&
                      exists.step())
                    {
                        has_table = true;
                    }
                }
                if (has_table) {
                    struct legacy_row {
                        std::string  provider;
                        std::string  scope;
                        std::string  kind;
                        std::string  data;
                        std::int64_t created = 0;
                        std::int64_t updated = 0;
                    };

                    std::vector<legacy_row> legacy;
                    {
                        statement rows;
                        if (!rows.prepare("SELECT provider, scope, kind, data, time_created, time_updated "
                                          "FROM ai_conversation"))
                        {
                            error = "state: could not read saved AI conversations: " + sqlite_error();
                            return false;
                        }
                        while (rows.step()) {
                            legacy.push_back(legacy_row{
                              .provider = column_text(rows.ptr, 0),
                              .scope    = column_text(rows.ptr, 1),
                              .kind     = column_text(rows.ptr, 2),
                              .data     = column_text(rows.ptr, 3),
                              .created  = column_int(rows.ptr, 4),
                              .updated  = column_int(rows.ptr, 5),
                            });
                        }
                    }
                    for (auto const& row : legacy) {
                        json data = json::parse(row.data, nullptr, false);
                        if (data.is_discarded() || !data.is_object()) {
                            continue;
                        }
                        if (row.provider == "debate") {
                            // Keep the legacy participant payload in metadata;
                            // the reader understands both this and the newer
                            // provider-session-backed form.
                            session_record session;
                            session.id           = "ai/debate/" + row.kind;
                            session.kind         = "ai-debate";
                            session.provider     = "debate";
                            session.metadata     = data.dump();
                            session.time_created = row.created;
                            session.time_updated = row.updated;
                            if (!create_session(session, error)) {
                                return false;
                            }
                            continue;
                        }
                        json history =
                          data.contains("history") && data["history"].is_array() ? data["history"] : json::array();
                        json messages =
                          data.contains("messages") && data["messages"].is_array() ? data["messages"] : json::array();
                        bool const structured = !messages.empty();
                        auto const now        = now_seconds();

                        session_record session;
                        session.id           = "ai/" + row.provider + "/" + row.scope;
                        session.kind         = "ai";
                        session.provider     = row.provider;
                        session.model        = data.value("model", "");
                        session.time_created = row.created;
                        session.time_updated = row.updated;
                        json metadata{
                          {"provider", row.provider},
                          {"scope", row.scope},
                          {"transcript", structured ? "messages" : "history"},
                          {
                           "provider_state", {
                              {"conversation_id", data.value("conversation_id", "")},
                              {"resume", data.contains("resume") ? data["resume"] : json::object()},
                              {"catalog", data.value("catalog", "")},
                              {"updated", data.value("updated", static_cast<double>(row.updated))},
                            }, },
                        };
                        session.metadata = metadata.dump();
                        if (!create_session(session, error)) {
                            return false;
                        }

                        std::vector<message_record> rows;
                        json const&                 source = structured ? messages : history;
                        std::size_t                 index  = 0;
                        for (auto const& entry : source) {
                            if (!entry.is_object()) {
                                continue;
                            }
                            message_record message;
                            message.id         = session.id + "-m" + std::to_string(index);
                            message.session_id = session.id;
                            message.role       = entry.value("role", "");
                            message.seq        = static_cast<std::int64_t>(index);
                            if (structured) {
                                message.data = entry.dump();
                            } else {
                                json payload{
                                  {"text", entry.value("text", "")},
                                };
                                if (entry.contains("kind")) {
                                    payload["kind"] = entry["kind"];
                                }
                                if (entry.contains("context")) {
                                    payload["context"] = entry["context"];
                                }
                                message.data = payload.dump();
                            }
                            message.time_created = row.updated == 0 ? now : row.updated;
                            rows.push_back(std::move(message));
                            ++index;
                        }
                        if (!replace_messages(session.id, rows, error)) {
                            return false;
                        }
                    }
                    if (!exec_locked("DROP TABLE IF EXISTS ai_conversation")) {
                        error = "state: could not retire the ai_conversation table: " + sqlite_error();
                        return false;
                    }
                }
                if (!exec_locked("PRAGMA user_version = 4")) {
                    error = "state: could not record the schema version: " + sqlite_error();
                    return false;
                }
            }
            if (version_value < 5) {
                // Simplify the schema: drop dead tables/columns and redundant
                // indexes, and replace the surrogate-keyed permission/stash
                // tables with natural primary keys.
                for (char const* sql :
                     {
                       "DROP INDEX IF EXISTS turn_session_seq",
                       "DROP INDEX IF EXISTS message_session_seq",
                       "DROP INDEX IF EXISTS message_turn",
                       "DROP INDEX IF EXISTS permission_project_action",
                       "DROP TABLE IF EXISTS part",
                       "DROP TABLE IF EXISTS branch",
                       "DROP TABLE IF EXISTS facts_entry",
                       "DROP TABLE IF EXISTS facts_state",
                       "DROP TABLE IF EXISTS blob_ref",
                       "DROP TABLE IF EXISTS blob",
                       "DROP TABLE IF EXISTS project_directory",
                     })
                {
                    if (!exec_locked(sql)) {
                        error = "state: could not simplify the schema: " + sqlite_error();
                        return false;
                    }
                }
                for (auto const& [table, column] :
                     std::initializer_list<std::pair<char const*, char const*>>{
                       {   "turn",       "output"},
                       {   "turn",        "merge"},
                       {   "turn",      "started"},
                       {   "turn",     "git_root"},
                       {   "turn", "terminal_key"},
                       {   "turn", "output_bytes"},
                       {   "turn",     "redacted"},
                       {"segment",  "facts_delta"},
                       {"message",      "turn_id"},
                       {"session",         "cost"},
                })
                {
                    if (!drop_column_if_exists(table, column, error)) {
                        return false;
                    }
                }
                if (table_exists("stash")) {
                    if (!exec_locked(
                          "DROP TABLE IF EXISTS stash_v5;"
                          "CREATE TABLE stash_v5 ("
                          "name TEXT NOT NULL, scope TEXT NOT NULL, directory TEXT, data TEXT NOT NULL, "
                          "time_created INTEGER NOT NULL, time_updated INTEGER NOT NULL, "
                          "PRIMARY KEY (scope, name));"
                          "INSERT OR REPLACE INTO stash_v5(name, scope, directory, data, time_created, time_updated) "
                          "SELECT name, COALESCE(scope, ''), directory, data, time_created, time_updated FROM stash;"
                          "DROP TABLE stash;"
                          "ALTER TABLE stash_v5 RENAME TO stash;"))
                    {
                        error = "state: could not simplify the stash table: " + sqlite_error();
                        return false;
                    }
                }
                if (table_exists("permission")) {
                    if (
                      !exec_locked(
                        "DROP TABLE IF EXISTS permission_v5;"
                        "CREATE TABLE permission_v5 ("
                        "project_id TEXT NOT NULL, action TEXT NOT NULL, resource TEXT NOT NULL, "
                        "time_created INTEGER NOT NULL, time_updated INTEGER NOT NULL, "
                        "PRIMARY KEY (project_id, action, resource));"
                        "INSERT OR REPLACE INTO permission_v5(project_id, action, resource, time_created, "
                        "time_updated) SELECT project_id, action, resource, time_created, time_updated FROM permission;"
                        "DROP TABLE permission;"
                        "ALTER TABLE permission_v5 RENAME TO permission;"))
                    {
                        error = "state: could not simplify the permission table: " + sqlite_error();
                        return false;
                    }
                }
                if (!exec_locked("PRAGMA user_version = 5")) {
                    error = "state: could not record the schema version: " + sqlite_error();
                    return false;
                }
            }
            if (version_value < 6) {
                if (!table_column_exists("turn", "status")) {
                    if (!exec_locked("ALTER TABLE turn ADD COLUMN status INTEGER NOT NULL DEFAULT 0")) {
                        error = "state: could not add turn.status: " + sqlite_error();
                        return false;
                    }
                }
                if (table_column_exists("turn", "finished")) {
                    if (!exec_locked("UPDATE turn SET status = CASE WHEN finished = 0 THEN 0 "
                                     "WHEN incomplete != 0 THEN 2 ELSE 1 END"))
                    {
                        error = "state: could not migrate turn status: " + sqlite_error();
                        return false;
                    }
                    if (!drop_column_if_exists("turn", "incomplete", error) ||
                        !drop_column_if_exists("turn", "finished", error))
                    {
                        return false;
                    }
                }
                if (table_column_exists("turn", "exit")) {
                    if (!exec_locked("ALTER TABLE turn RENAME COLUMN exit TO exit_code")) {
                        error = "state: could not rename turn.exit: " + sqlite_error();
                        return false;
                    }
                }
                if (!exec_locked("UPDATE session SET time_archived = NULL WHERE time_archived = 0")) {
                    error = "state: could not normalize session.time_archived: " + sqlite_error();
                    return false;
                }
                if (!drop_column_if_exists("message", "time_updated", error)) {
                    return false;
                }
                if (!exec_locked("PRAGMA user_version = 6")) {
                    error = "state: could not record the schema version: " + sqlite_error();
                    return false;
                }
            }
            if (!exec_locked("INSERT OR IGNORE INTO migration(id, time_completed) VALUES ('20261210_initial', " +
                             std::to_string(now_seconds()) + ")"))
            {
                error = "state: could not record the migration: " + sqlite_error();
                return false;
            }
            // A default project so every session has a valid project_id without
            // callers having to create one first.
            if (!exec_locked("INSERT OR IGNORE INTO project(id, worktree, vcs, name, time_created, time_updated) "
                             "VALUES ('default', '', NULL, 'default', 0, 0)"))
            {
                error = "state: could not seed the default project: " + sqlite_error();
                return false;
            }
            return true;
        }

        // ---- row mapping ---------------------------------------------------

        session_record read_session(sqlite3_stmt* stmt) {
            session_record out;
            out.id              = column_text(stmt, 0);
            out.project_id      = column_text(stmt, 1);
            out.parent_id       = column_text(stmt, 2);
            out.fork_session_id = column_text(stmt, 3);
            out.fork_boundary   = column_text(stmt, 4);
            out.kind            = column_text(stmt, 5);
            out.directory       = column_text(stmt, 6);
            out.title           = column_text(stmt, 7);
            out.provider        = column_text(stmt, 8);
            out.model           = column_text(stmt, 9);
            out.agent           = column_text(stmt, 10);
            out.metadata        = column_text(stmt, 11);
            out.tokens_input    = column_int(stmt, 12);
            out.tokens_output   = column_int(stmt, 13);
            out.time_created    = column_int(stmt, 14);
            out.time_updated    = column_int(stmt, 15);
            out.time_archived   = column_int(stmt, 16);
            return out;
        }

        constexpr std::string_view kSessionColumns =
          "id, project_id, parent_id, fork_session_id, fork_boundary, kind, directory, title, provider, model, "
          "agent, metadata, tokens_input, tokens_output, time_created, time_updated, time_archived";

        turn_record read_turn(sqlite3_stmt* stmt) {
            turn_record out;
            out.id           = column_text(stmt, 0);
            out.session_id   = column_text(stmt, 1);
            out.parent_id    = column_text(stmt, 2);
            out.seq          = column_int(stmt, 3);
            out.ts           = column_int(stmt, 4);
            out.kind         = column_text(stmt, 5);
            out.input        = column_text(stmt, 6);
            out.facts_delta  = column_text(stmt, 7);
            out.exit_code    = static_cast<int>(column_int(stmt, 8));
            out.status       = static_cast<turn_status>(column_int(stmt, 9));
            out.time_created = column_int(stmt, 10);
            out.time_updated = column_int(stmt, 11);
            out.argv         = column_text(stmt, 12);
            out.cwd          = column_text(stmt, 13);
            out.terminal_sid = column_int(stmt, 14);
            out.terminal_tty = column_text(stmt, 15);
            out.agent        = column_text(stmt, 16);
            return out;
        }

        constexpr std::string_view kTurnColumns =
          "id, session_id, parent_id, seq, ts, kind, input, facts_delta, exit_code, status, "
          "time_created, time_updated, argv, cwd, terminal_sid, terminal_tty, agent";

        segment_record read_segment(sqlite3_stmt* stmt) {
            segment_record out;
            out.turn_id        = column_text(stmt, 0);
            out.index          = static_cast<std::size_t>(column_int(stmt, 1));
            out.name           = column_text(stmt, 2);
            out.role           = column_text(stmt, 3);
            out.args           = column_text(stmt, 4);
            out.body           = column_text(stmt, 5);
            out.merge          = column_text(stmt, 6);
            out.status         = column_text(stmt, 7);
            out.text           = column_text(stmt, 8);
            out.input          = column_text(stmt, 9);
            out.emitted        = column_int(stmt, 10) != 0;
            out.redacted       = column_int(stmt, 11) != 0;
            out.original_bytes = static_cast<std::size_t>(column_int(stmt, 12));
            return out;
        }

        message_record read_message(sqlite3_stmt* stmt) {
            message_record out;
            out.id           = column_text(stmt, 0);
            out.session_id   = column_text(stmt, 1);
            out.role         = column_text(stmt, 2);
            out.seq          = column_int(stmt, 3);
            out.data         = column_text(stmt, 4);
            out.time_created = column_int(stmt, 5);
            return out;
        }

        std::string default_project_id() {
            return "default";
        }

    } // namespace

    // ---- lifecycle ---------------------------------------------------------

    std::filesystem::path root() {
        if (auto value = env::value("PROMPT_STATE_DIR"); !value.empty()) {
            return value;
        }
        if (auto value = env::value("PROMPT_HISTORY_DIR"); !value.empty()) {
            return value;
        }
        if (auto base = env::state_home()) {
            return *base / "prompt";
        }
        return {};
    }

    std::filesystem::path database_path() {
        auto const base = root();
        return base.empty() ? std::filesystem::path{} : base / "dana.db";
    }

    bool open(std::string& error) {
        std::scoped_lock const lock(g_mutex);
        if (g_opened && g_db != nullptr) {
            return true;
        }
        auto const path = database_path();
        if (path.empty()) {
            error = "state: no state directory (set PROMPT_STATE_DIR, XDG_STATE_HOME or HOME)";
            return false;
        }
        std::error_code ec;
        std::filesystem::create_directories(path.parent_path(), ec);
        if (ec) {
            error = "state: could not create the state directory: " + ec.message();
            return false;
        }
        if (sqlite3_open_v2(path.c_str(),
                            &g_db,
                            SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX,
                            nullptr) != SQLITE_OK)
        {
            error = "state: could not open " + path.string() + ": " + sqlite_error();
            if (g_db != nullptr) {
                sqlite3_close(g_db);
                g_db = nullptr;
            }
            return false;
        }
        g_opened = true;
        g_path   = path.string();
        (void) exec_locked("PRAGMA journal_mode = WAL");
        (void) exec_locked("PRAGMA synchronous = NORMAL");
        (void) exec_locked("PRAGMA foreign_keys = ON");
        (void) exec_locked("PRAGMA busy_timeout = 5000");
        if (!migrate_locked(error)) {
            sqlite3_close(g_db);
            g_db     = nullptr;
            g_opened = false;
            return false;
        }
        return true;
    }

    void close() {
        std::scoped_lock const lock(g_mutex);
        if (g_db != nullptr) {
            sqlite3_close(g_db);
            g_db = nullptr;
        }
        g_opened = false;
        g_tx     = false;
        g_path.clear();
    }

    bool available() {
        std::scoped_lock const lock(g_mutex);
        return g_opened && g_db != nullptr;
    }

    bool transaction(std::function<bool()> const& fn, std::string& error) {
        std::scoped_lock const lock(g_mutex);
        if (!ensure_open_locked(error) || !begin_locked(error)) {
            return false;
        }
        bool const ok = fn();
        return finish_locked(ok, error);
    }

    std::string make_id(std::string_view prefix) {
        return make_timestamp_id(prefix);
    }

    std::int64_t now_seconds() {
        return static_cast<std::int64_t>(std::chrono::system_clock::to_time_t(std::chrono::system_clock::now()));
    }

    // ---- sessions ----------------------------------------------------------

    bool create_session(session_record const& record, std::string& error) {
        return with_write(
          [&] {
              statement stmt;
              if (!stmt.prepare(
                    "INSERT INTO session (" + std::string(kSessionColumns) +
                    ") VALUES (?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?) "
                    "ON CONFLICT(id) DO UPDATE SET project_id=excluded.project_id, "
                    "parent_id=excluded.parent_id, fork_session_id=excluded.fork_session_id, "
                    "fork_boundary=excluded.fork_boundary, kind=excluded.kind, "
                    "directory=excluded.directory, title=CASE WHEN excluded.title = '' "
                    "THEN session.title ELSE excluded.title END, provider=excluded.provider, "
                    "model=excluded.model, agent=excluded.agent, metadata=excluded.metadata, "
                    "tokens_input=excluded.tokens_input, "
                    "tokens_output=excluded.tokens_output, time_updated=excluded.time_updated, "
                    "time_archived=excluded.time_archived"))
              {
                  return false;
              }
              auto const project = record.project_id.empty() ? default_project_id() : record.project_id;
              bind_text(stmt.ptr, 1, record.id);
              bind_text(stmt.ptr, 2, project);
              bind_opt_text(stmt.ptr, 3, record.parent_id);
              bind_opt_text(stmt.ptr, 4, record.fork_session_id);
              bind_opt_text(stmt.ptr, 5, record.fork_boundary);
              bind_text(stmt.ptr, 6, record.kind);
              bind_text(stmt.ptr, 7, record.directory);
              bind_text(stmt.ptr, 8, record.title);
              bind_text(stmt.ptr, 9, record.provider);
              bind_text(stmt.ptr, 10, record.model);
              bind_text(stmt.ptr, 11, record.agent);
              bind_text(stmt.ptr, 12, record.metadata);
              bind_int(stmt.ptr, 13, record.tokens_input);
              bind_int(stmt.ptr, 14, record.tokens_output);
              bind_int(stmt.ptr, 15, record.time_created == 0 ? now_seconds() : record.time_created);
              bind_int(stmt.ptr, 16, record.time_updated == 0 ? now_seconds() : record.time_updated);
              if (record.time_archived == 0) {
                  sqlite3_bind_null(stmt.ptr, 17);
              } else {
                  bind_int(stmt.ptr, 17, record.time_archived);
              }
              return stmt.done();
          },
          error);
    }

    bool update_session(session_record const& record, std::string& error) {
        return create_session(record, error);
    }

    bool remove_session(std::string_view id, std::string& error) {
        return with_write(
          [&] {
              // Session lineage columns are foreign keys without a cascade:
              // clear references from forks/children before deleting the row.
              for (char const* sql :
                   {
                     "UPDATE session SET fork_session_id = NULL, fork_boundary = NULL WHERE fork_session_id = ?",
                     "UPDATE session SET parent_id = NULL WHERE parent_id = ?",
                   })
              {
                  statement clear;
                  if (!clear.prepare(sql)) {
                      return false;
                  }
                  bind_text(clear.ptr, 1, id);
                  if (!clear.done()) {
                      return false;
                  }
              }
              statement stmt;
              if (!stmt.prepare("DELETE FROM session WHERE id = ?")) {
                  return false;
              }
              bind_text(stmt.ptr, 1, id);
              return stmt.done();
          },
          error);
    }

    std::optional<session_record> load_session(std::string_view id, std::string& error) {
        std::optional<session_record> out;
        bool const                    ok = with_read(
          [&] {
              statement stmt;
              if (!stmt.prepare("SELECT " + std::string(kSessionColumns) + " FROM session WHERE id = ?")) {
                  return false;
              }
              bind_text(stmt.ptr, 1, id);
              if (stmt.step()) {
                  out = read_session(stmt.ptr);
              }
              return true;
          },
          error);
        if (!ok) {
            return std::nullopt;
        }
        return out;
    }

    std::vector<session_summary> list_sessions(session_filter const& filter, std::string& error) {
        std::vector<session_summary> out;
        (void) with_read(
          [&] {
              std::string sql =
                "SELECT s.id, s.kind, s.directory, s.title, s.provider, s.model, s.time_created, s.time_updated, "
                "(SELECT COUNT(*) FROM turn t WHERE t.session_id = s.id) FROM session s WHERE 1=1";
              if (!filter.directory.empty()) {
                  sql += " AND s.directory = ?";
              }
              if (!filter.project_id.empty()) {
                  sql += " AND s.project_id = ?";
              }
              if (!filter.kind.empty()) {
                  sql += " AND s.kind = ?";
              }
              if (!filter.include_archived) {
                  sql += " AND s.time_archived IS NULL";
              }
              sql += " ORDER BY s.time_updated DESC";
              if (filter.limit > 0) {
                  sql += " LIMIT " + std::to_string(filter.limit);
              }
              statement stmt;
              if (!stmt.prepare(sql)) {
                  return false;
              }
              int index = 1;
              if (!filter.directory.empty()) {
                  bind_text(stmt.ptr, index++, filter.directory);
              }
              if (!filter.project_id.empty()) {
                  bind_text(stmt.ptr, index++, filter.project_id);
              }
              if (!filter.kind.empty()) {
                  bind_text(stmt.ptr, index++, filter.kind);
              }
              while (stmt.step()) {
                  session_summary item;
                  item.id           = column_text(stmt.ptr, 0);
                  item.kind         = column_text(stmt.ptr, 1);
                  item.directory    = column_text(stmt.ptr, 2);
                  item.title        = column_text(stmt.ptr, 3);
                  item.provider     = column_text(stmt.ptr, 4);
                  item.model        = column_text(stmt.ptr, 5);
                  item.time_created = column_int(stmt.ptr, 6);
                  item.time_updated = column_int(stmt.ptr, 7);
                  item.turn_count   = column_int(stmt.ptr, 8);
                  out.push_back(std::move(item));
              }
              return true;
          },
          error);
        return out;
    }

    bool set_session_title(std::string_view id, std::string_view title, std::string& error) {
        return with_write(
          [&] {
              statement stmt;
              if (!stmt.prepare("UPDATE session SET title = ?, time_updated = ? WHERE id = ?")) {
                  return false;
              }
              bind_text(stmt.ptr, 1, title);
              bind_int(stmt.ptr, 2, now_seconds());
              bind_text(stmt.ptr, 3, id);
              return stmt.done();
          },
          error);
    }

    bool backfill_titles(std::string& error) {
        return with_write(
          [&] {
              statement sessions;
              if (!sessions.prepare("SELECT id FROM session WHERE title IS NULL OR title = ''")) {
                  return false;
              }
              std::vector<std::string> ids;
              while (sessions.step()) {
                  ids.push_back(column_text(sessions.ptr, 0));
              }
              for (auto const& id : ids) {
                  statement message;
                  if (!message.prepare(
                        "SELECT data FROM message WHERE session_id = ? AND role = 'user' ORDER BY seq LIMIT 1"))
                  {
                      return false;
                  }
                  bind_text(message.ptr, 1, id);
                  if (!message.step()) {
                      continue;
                  }
                  auto const        data  = json::parse(column_text(message.ptr, 0), nullptr, false);
                  std::string const text  = data.is_object() ? data.value("text", std::string{}) : std::string{};
                  std::string const title = offline_title(text);
                  if (title.empty()) {
                      continue;
                  }
                  statement update;
                  if (!update.prepare("UPDATE session SET title = ? WHERE id = ?")) {
                      return false;
                  }
                  bind_text(update.ptr, 1, title);
                  bind_text(update.ptr, 2, id);
                  if (!update.done()) {
                      return false;
                  }
              }
              return true;
          },
          error);
    }

    bool remove_empty_sessions(std::string& error) {
        return with_write(
          [&] {
              statement stmt;
              // A session is empty when it has neither messages nor turns.
              // Empty tabs are no longer persisted, but this clears rows left
              // behind by older builds.
              if (!stmt.prepare("DELETE FROM session WHERE id NOT IN (SELECT session_id FROM message) "
                                "AND id NOT IN (SELECT session_id FROM turn)"))
              {
                  return false;
              }
              return stmt.done();
          },
          error);
    }

    // ---- turns -------------------------------------------------------------

    bool append_turn(turn_record const& turn, std::string& error) {
        return with_write(
          [&] {
              statement stmt;
              if (!stmt.prepare(
                    "INSERT INTO turn (" + std::string(kTurnColumns) +
                    ") VALUES (?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?) "
                    "ON CONFLICT(id) DO UPDATE SET parent_id=excluded.parent_id, seq=excluded.seq, "
                    "ts=excluded.ts, kind=excluded.kind, input=excluded.input, "
                    "facts_delta=excluded.facts_delta, exit_code=excluded.exit_code, "
                    "status=excluded.status, "
                    "time_updated=excluded.time_updated, "
                    "argv=excluded.argv, cwd=excluded.cwd, "
                    "terminal_sid=excluded.terminal_sid, "
                    "terminal_tty=excluded.terminal_tty, "
                    "agent=excluded.agent"))
              {
                  return false;
              }
              bind_text(stmt.ptr, 1, turn.id);
              bind_text(stmt.ptr, 2, turn.session_id);
              bind_opt_text(stmt.ptr, 3, turn.parent_id);
              bind_int(stmt.ptr, 4, turn.seq);
              bind_int(stmt.ptr, 5, turn.ts == 0 ? now_seconds() : turn.ts);
              bind_text(stmt.ptr, 6, turn.kind);
              bind_text(stmt.ptr, 7, turn.input);
              bind_text(stmt.ptr, 8, turn.facts_delta);
              bind_int(stmt.ptr, 9, turn.exit_code);
              bind_int(stmt.ptr, 10, static_cast<std::int64_t>(turn.status));
              bind_int(stmt.ptr, 11, turn.time_created == 0 ? now_seconds() : turn.time_created);
              bind_int(stmt.ptr, 12, turn.time_updated == 0 ? now_seconds() : turn.time_updated);
              bind_text(stmt.ptr, 13, turn.argv);
              bind_text(stmt.ptr, 14, turn.cwd);
              bind_int(stmt.ptr, 15, turn.terminal_sid);
              bind_text(stmt.ptr, 16, turn.terminal_tty);
              bind_text(stmt.ptr, 17, turn.agent);
              return stmt.done();
          },
          error);
    }

    bool update_turn(turn_record const& turn, std::string& error) {
        return append_turn(turn, error);
    }

    bool remove_turn(std::string_view id, std::string& error) {
        return with_write(
          [&] {
              statement stmt;
              if (!stmt.prepare("DELETE FROM turn WHERE id = ?")) {
                  return false;
              }
              bind_text(stmt.ptr, 1, id);
              return stmt.done();
          },
          error);
    }

    std::optional<turn_record> load_turn(std::string_view id, std::string& error) {
        std::optional<turn_record> out;
        (void) with_read(
          [&] {
              statement stmt;
              if (!stmt.prepare("SELECT " + std::string(kTurnColumns) + " FROM turn WHERE id = ?")) {
                  return false;
              }
              bind_text(stmt.ptr, 1, id);
              if (stmt.step()) {
                  out = read_turn(stmt.ptr);
              }
              return true;
          },
          error);
        return out;
    }

    std::vector<turn_record> session_turns(std::string_view session_id, std::string& error) {
        std::vector<turn_record> out;
        (void) with_read(
          [&] {
              statement stmt;
              if (!stmt.prepare(
                    "SELECT " + std::string(kTurnColumns) + " FROM turn WHERE session_id = ? ORDER BY seq ASC"))
              {
                  return false;
              }
              bind_text(stmt.ptr, 1, session_id);
              while (stmt.step()) {
                  out.push_back(read_turn(stmt.ptr));
              }
              return true;
          },
          error);
        return out;
    }

    std::vector<turn_record> list_turns(turn_filter const& filter, std::string& error) {
        std::vector<turn_record> out;
        (void) with_read(
          [&] {
              std::string sql = "SELECT " + std::string(kTurnColumns) + " FROM turn t WHERE 1=1";
              if (!filter.session_id.empty()) {
                  sql += " AND t.session_id = ?";
              }
              if (!filter.directory.empty()) {
                  sql += " AND t.session_id IN (SELECT id FROM session WHERE directory = ?)";
              }
              if (!filter.kind.empty()) {
                  sql += " AND t.kind = ?";
              }
              if (filter.since > 0) {
                  sql += " AND t.ts >= ?";
              }
              sql += " ORDER BY t.ts DESC, t.id DESC";
              if (filter.limit > 0) {
                  sql += " LIMIT " + std::to_string(filter.limit);
              }
              statement stmt;
              if (!stmt.prepare(sql)) {
                  return false;
              }
              int index = 1;
              if (!filter.session_id.empty()) {
                  bind_text(stmt.ptr, index++, filter.session_id);
              }
              if (!filter.directory.empty()) {
                  bind_text(stmt.ptr, index++, filter.directory);
              }
              if (!filter.kind.empty()) {
                  bind_text(stmt.ptr, index++, filter.kind);
              }
              if (filter.since > 0) {
                  bind_int(stmt.ptr, index++, filter.since);
              }
              while (stmt.step()) {
                  out.push_back(read_turn(stmt.ptr));
              }
              return true;
          },
          error);
        return out;
    }

    // ---- segments ----------------------------------------------------------

    bool append_segment(segment_record const& segment, std::string& error) {
        return with_write(
          [&] {
              statement stmt;
              if (!stmt.prepare("INSERT OR REPLACE INTO segment "
                                "(turn_id, idx, name, role, args, body, merge, status, text, input, emitted, "
                                "redacted, original_bytes) VALUES (?,?,?,?,?,?,?,?,?,?,?,?,?)"))
              {
                  return false;
              }
              bind_text(stmt.ptr, 1, segment.turn_id);
              bind_int(stmt.ptr, 2, static_cast<std::int64_t>(segment.index));
              bind_text(stmt.ptr, 3, segment.name);
              bind_text(stmt.ptr, 4, segment.role);
              bind_text(stmt.ptr, 5, segment.args);
              bind_text(stmt.ptr, 6, segment.body);
              bind_text(stmt.ptr, 7, segment.merge);
              bind_text(stmt.ptr, 8, segment.status);
              bind_text(stmt.ptr, 9, segment.text);
              bind_text(stmt.ptr, 10, segment.input);
              bind_int(stmt.ptr, 11, segment.emitted ? 1 : 0);
              bind_int(stmt.ptr, 12, segment.redacted ? 1 : 0);
              bind_int(stmt.ptr, 13, static_cast<std::int64_t>(segment.original_bytes));
              return stmt.done();
          },
          error);
    }

    std::vector<segment_record> turn_segments(std::string_view turn_id, std::string& error) {
        std::vector<segment_record> out;
        (void) with_read(
          [&] {
              statement stmt;
              if (!stmt.prepare("SELECT turn_id, idx, name, role, args, body, merge, status, text, input, emitted, "
                                "redacted, original_bytes FROM segment WHERE turn_id = ? ORDER BY idx ASC"))
              {
                  return false;
              }
              bind_text(stmt.ptr, 1, turn_id);
              while (stmt.step()) {
                  out.push_back(read_segment(stmt.ptr));
              }
              return true;
          },
          error);
        return out;
    }

    // ---- messages / parts --------------------------------------------------

    bool append_message(message_record const& message, std::string& error) {
        return with_write(
          [&] {
              statement stmt;
              if (!stmt.prepare("INSERT INTO message (id, session_id, role, seq, data, time_created) "
                                "VALUES (?,?,?,?,?,?) "
                                "ON CONFLICT(id) DO UPDATE SET data=excluded.data"))
              {
                  return false;
              }
              bind_text(stmt.ptr, 1, message.id);
              bind_text(stmt.ptr, 2, message.session_id);
              bind_text(stmt.ptr, 3, message.role);
              bind_int(stmt.ptr, 4, message.seq);
              bind_text(stmt.ptr, 5, message.data);
              bind_int(stmt.ptr, 6, message.time_created == 0 ? now_seconds() : message.time_created);
              return stmt.done();
          },
          error);
    }

    std::vector<message_record> session_messages(std::string_view session_id, std::string& error) {
        std::vector<message_record> out;
        (void) with_read(
          [&] {
              statement stmt;
              if (!stmt.prepare("SELECT id, session_id, role, seq, data, time_created "
                                "FROM message WHERE session_id = ? ORDER BY seq ASC"))
              {
                  return false;
              }
              bind_text(stmt.ptr, 1, session_id);
              while (stmt.step()) {
                  out.push_back(read_message(stmt.ptr));
              }
              return true;
          },
          error);
        return out;
    }

    bool
    replace_messages(std::string_view session_id, std::vector<message_record> const& messages, std::string& error) {
        return with_write(
          [&] {
              statement remove;
              if (!remove.prepare("DELETE FROM message WHERE session_id = ?")) {
                  return false;
              }
              bind_text(remove.ptr, 1, session_id);
              if (!remove.done()) {
                  return false;
              }
              for (auto const& message : messages) {
                  statement stmt;
                  if (!stmt.prepare("INSERT INTO message (id, session_id, role, seq, data, time_created) "
                                    "VALUES (?,?,?,?,?,?)"))
                  {
                      return false;
                  }
                  bind_text(stmt.ptr, 1, message.id);
                  bind_text(stmt.ptr, 2, session_id);
                  bind_text(stmt.ptr, 3, message.role);
                  bind_int(stmt.ptr, 4, message.seq);
                  bind_text(stmt.ptr, 5, message.data);
                  bind_int(stmt.ptr, 6, message.time_created == 0 ? now_seconds() : message.time_created);
                  if (!stmt.done()) {
                      return false;
                  }
              }
              return true;
          },
          error);
    }

    // ---- facts -------------------------------------------------------------

    bool set_facts_delta(std::string_view session_id,
                         std::string_view turn_id,
                         std::string_view delta_json,
                         std::string&     error) {
        return with_write(
          [&] {
              statement stmt;
              if (!stmt.prepare("UPDATE turn SET facts_delta = ? WHERE id = ? AND session_id = ?")) {
                  return false;
              }
              bind_text(stmt.ptr, 1, delta_json);
              bind_text(stmt.ptr, 2, turn_id);
              bind_text(stmt.ptr, 3, session_id);
              return stmt.done();
          },
          error);
    }

    std::string facts_at(std::string_view session_id, std::string_view turn_id, std::string& error) {
        std::vector<std::string> chain;
        bool const               ok = with_read(
          [&] {
              std::string current{turn_id};
              while (!current.empty()) {
                  statement stmt;
                  if (!stmt.prepare("SELECT parent_id, facts_delta FROM turn WHERE id = ? AND session_id = ?")) {
                      return false;
                  }
                  bind_text(stmt.ptr, 1, current);
                  bind_text(stmt.ptr, 2, session_id);
                  if (!stmt.step()) {
                      break;
                  }
                  chain.push_back(column_text(stmt.ptr, 1));
                  current = column_text(stmt.ptr, 0);
              }
              return true;
          },
          error);
        if (!ok) {
            return {};
        }
        json facts = json::object();
        for (auto const& entry : std::views::reverse(chain)) {
            if (entry.empty()) {
                continue;
            }
            json delta = json::parse(entry, nullptr, false);
            if (delta.is_discarded() || !delta.is_object()) {
                continue;
            }
            if (auto const set = delta.find("set"); set != delta.end() && set->is_object()) {
                for (auto const& [key, value] : set->items()) {
                    facts[key] = value;
                }
            }
            if (auto const unset = delta.find("unset"); unset != delta.end() && unset->is_array()) {
                for (auto const& key : *unset) {
                    if (key.is_string()) {
                        facts.erase(key.get<std::string>());
                    }
                }
            }
        }
        return facts.dump();
    }

    // ---- workspace / kv ----------------------------------------------------

    std::optional<workspace_record> workspace(std::string_view directory, std::string& error) {
        std::optional<workspace_record> out;
        (void) with_read(
          [&] {
              statement stmt;
              if (!stmt.prepare("SELECT directory, open, active, time_updated FROM workspace WHERE directory = ?")) {
                  return false;
              }
              bind_text(stmt.ptr, 1, directory);
              if (stmt.step()) {
                  workspace_record record;
                  record.directory    = column_text(stmt.ptr, 0);
                  record.active       = column_text(stmt.ptr, 2);
                  record.time_updated = column_int(stmt.ptr, 3);
                  auto const open     = json::parse(column_text(stmt.ptr, 1), nullptr, false);
                  if (open.is_array()) {
                      for (auto const& item : open) {
                          if (item.is_string()) {
                              record.open.push_back(item.get<std::string>());
                          }
                      }
                  }
                  out = std::move(record);
              }
              return true;
          },
          error);
        return out;
    }

    bool set_workspace(workspace_record const& record, std::string& error) {
        return with_write(
          [&] {
              json open = json::array();
              for (auto const& id : record.open) {
                  open.push_back(id);
              }
              statement stmt;
              if (!stmt.prepare("INSERT INTO workspace (directory, open, active, time_updated) VALUES (?,?,?,?) "
                                "ON CONFLICT(directory) DO UPDATE SET open=excluded.open, active=excluded.active, "
                                "time_updated=excluded.time_updated"))
              {
                  return false;
              }
              bind_text(stmt.ptr, 1, record.directory);
              bind_text(stmt.ptr, 2, open.dump());
              bind_text(stmt.ptr, 3, record.active);
              bind_int(stmt.ptr, 4, record.time_updated == 0 ? now_seconds() : record.time_updated);
              return stmt.done();
          },
          error);
    }

    std::optional<std::string> kv_get(std::string_view key, std::string& error) {
        std::optional<std::string> out;
        (void) with_read(
          [&] {
              statement stmt;
              if (!stmt.prepare("SELECT value FROM kv WHERE key = ?")) {
                  return false;
              }
              bind_text(stmt.ptr, 1, key);
              if (stmt.step()) {
                  out = column_text(stmt.ptr, 0);
              }
              return true;
          },
          error);
        return out;
    }

    bool kv_set(std::string_view key, std::string_view value, std::string& error) {
        return with_write(
          [&] {
              statement stmt;
              if (!stmt.prepare(
                    "INSERT INTO kv (key, value, time_created, time_updated) VALUES (?,?,?,?) "
                    "ON CONFLICT(key) DO UPDATE SET value=excluded.value, time_updated=excluded.time_updated"))
              {
                  return false;
              }
              auto const now = now_seconds();
              bind_text(stmt.ptr, 1, key);
              bind_text(stmt.ptr, 2, value);
              bind_int(stmt.ptr, 3, now);
              bind_int(stmt.ptr, 4, now);
              return stmt.done();
          },
          error);
    }

    bool kv_remove(std::string_view key, std::string& error) {
        return with_write(
          [&] {
              statement stmt;
              if (!stmt.prepare("DELETE FROM kv WHERE key = ?")) {
                  return false;
              }
              bind_text(stmt.ptr, 1, key);
              return stmt.done();
          },
          error);
    }

    // ---- saved approvals ---------------------------------------------------

    std::vector<permission_record> permission_list(std::string_view project_id, std::string& error) {
        std::vector<permission_record> out;
        (void) with_read(
          [&] {
              statement stmt;
              if (!stmt.prepare("SELECT project_id, action, resource, time_created, time_updated "
                                "FROM permission WHERE project_id = ? ORDER BY action, resource"))
              {
                  return false;
              }
              bind_text(stmt.ptr, 1, project_id);
              while (stmt.step()) {
                  out.push_back({
                    .project_id   = column_text(stmt.ptr, 0),
                    .action       = column_text(stmt.ptr, 1),
                    .resource     = column_text(stmt.ptr, 2),
                    .time_created = column_int(stmt.ptr, 3),
                    .time_updated = column_int(stmt.ptr, 4),
                  });
              }
              return true;
          },
          error);
        return out;
    }

    bool permission_save(std::string_view project_id,
                         std::string_view action,
                         std::string_view resource,
                         std::string&     error) {
        return with_write(
          [&] {
              statement stmt;
              if (!stmt.prepare("INSERT INTO permission (project_id, action, resource, time_created, time_updated) "
                                "VALUES (?,?,?,?,?) ON CONFLICT(project_id, action, resource) DO UPDATE SET "
                                "time_updated=excluded.time_updated"))
              {
                  return false;
              }
              auto const now = now_seconds();
              bind_text(stmt.ptr, 1, project_id);
              bind_text(stmt.ptr, 2, action);
              bind_text(stmt.ptr, 3, resource);
              bind_int(stmt.ptr, 4, now);
              bind_int(stmt.ptr, 5, now);
              return stmt.done();
          },
          error);
    }

    bool permission_remove(
      std::string_view project_id,
      std::string_view action,
      std::string_view resource,
      std::string&     error) {
        return with_write(
          [&] {
              statement stmt;
              if (!stmt.prepare("DELETE FROM permission WHERE project_id = ? AND action = ? AND resource = ?")) {
                  return false;
              }
              bind_text(stmt.ptr, 1, project_id);
              bind_text(stmt.ptr, 2, action);
              bind_text(stmt.ptr, 3, resource);
              return stmt.done();
          },
          error);
    }

    bool permission_clear(std::string_view project_id, std::string& error) {
        return with_write(
          [&] {
              statement stmt;
              if (!stmt.prepare("DELETE FROM permission WHERE project_id = ?")) {
                  return false;
              }
              bind_text(stmt.ptr, 1, project_id);
              return stmt.done();
          },
          error);
    }

    // ---- stashes -----------------------------------------------------------

    bool stash_put(stash_record const& record, std::string& error) {
        return with_write(
          [&] {
              statement stmt;
              if (!stmt.prepare("INSERT INTO stash (name, scope, directory, data, time_created, time_updated) "
                                "VALUES (?,?,?,?,?,?) ON CONFLICT(scope, name) DO UPDATE SET "
                                "data=excluded.data, directory=excluded.directory, time_updated=excluded.time_updated"))
              {
                  return false;
              }
              auto const now = now_seconds();
              bind_text(stmt.ptr, 1, record.name);
              bind_text(stmt.ptr, 2, record.scope);
              bind_text(stmt.ptr, 3, record.directory);
              bind_text(stmt.ptr, 4, record.data);
              bind_int(stmt.ptr, 5, record.time_created == 0 ? now : record.time_created);
              bind_int(stmt.ptr, 6, record.time_updated == 0 ? now : record.time_updated);
              return stmt.done();
          },
          error);
    }

    std::optional<stash_record> stash_get(std::string_view scope, std::string_view name, std::string& error) {
        std::optional<stash_record> out;
        (void) with_read(
          [&] {
              statement stmt;
              if (!stmt.prepare("SELECT name, scope, directory, data, time_created, time_updated FROM stash "
                                "WHERE scope = ? AND name = ?"))
              {
                  return false;
              }
              bind_text(stmt.ptr, 1, scope);
              bind_text(stmt.ptr, 2, name);
              if (stmt.step()) {
                  stash_record record;
                  record.name         = column_text(stmt.ptr, 0);
                  record.scope        = column_text(stmt.ptr, 1);
                  record.directory    = column_text(stmt.ptr, 2);
                  record.data         = column_text(stmt.ptr, 3);
                  record.time_created = column_int(stmt.ptr, 4);
                  record.time_updated = column_int(stmt.ptr, 5);
                  out                 = std::move(record);
              }
              return true;
          },
          error);
        return out;
    }

    std::vector<stash_record> stash_list(std::string_view scope, std::string& error) {
        std::vector<stash_record> out;
        (void) with_read(
          [&] {
              statement stmt;
              if (!stmt.prepare("SELECT name, scope, directory, data, time_created, time_updated FROM stash "
                                "WHERE scope = ? ORDER BY time_updated DESC"))
              {
                  return false;
              }
              bind_text(stmt.ptr, 1, scope);
              while (stmt.step()) {
                  stash_record record;
                  record.name         = column_text(stmt.ptr, 0);
                  record.scope        = column_text(stmt.ptr, 1);
                  record.directory    = column_text(stmt.ptr, 2);
                  record.data         = column_text(stmt.ptr, 3);
                  record.time_created = column_int(stmt.ptr, 4);
                  record.time_updated = column_int(stmt.ptr, 5);
                  out.push_back(std::move(record));
              }
              return true;
          },
          error);
        return out;
    }

    bool stash_remove(std::string_view scope, std::string_view name, std::string& error) {
        return with_write(
          [&] {
              statement stmt;
              if (!stmt.prepare("DELETE FROM stash WHERE scope = ? AND name = ?")) {
                  return false;
              }
              bind_text(stmt.ptr, 1, scope);
              bind_text(stmt.ptr, 2, name);
              return stmt.done();
          },
          error);
    }

    bool stash_update(
      std::string_view                                                     scope,
      std::string_view                                                     name,
      std::string_view                                                     directory,
      std::function<std::optional<std::string>(std::string const*)> const& fn,
      std::string&                                                         error) {
        return with_write(
          [&] {
              std::optional<std::string> existing;
              {
                  statement select;
                  if (!select.prepare("SELECT data FROM stash WHERE scope = ? AND name = ?")) {
                      return false;
                  }
                  bind_text(select.ptr, 1, scope);
                  bind_text(select.ptr, 2, name);
                  if (select.step()) {
                      existing = column_text(select.ptr, 0);
                  }
              }

              auto updated = fn(existing ? &*existing : nullptr);
              if (!updated) {
                  return true;
              }

              statement stmt;
              if (!stmt.prepare("INSERT INTO stash (name, scope, directory, data, time_created, time_updated) "
                                "VALUES (?,?,?,?,?,?) ON CONFLICT(scope, name) DO UPDATE SET "
                                "data=excluded.data, directory=excluded.directory, time_updated=excluded.time_updated"))
              {
                  return false;
              }
              auto const now = now_seconds();
              bind_text(stmt.ptr, 1, name);
              bind_text(stmt.ptr, 2, scope);
              bind_text(stmt.ptr, 3, directory);
              bind_text(stmt.ptr, 4, *updated);
              bind_int(stmt.ptr, 5, now);
              bind_int(stmt.ptr, 6, now);
              return stmt.done();
          },
          error);
    }

    // ---- maintenance -------------------------------------------------------

    bool purge(std::int64_t cutoff, std::size_t keep, std::string& error) {
        return with_write(
          [&] {
              auto const effective = cutoff <= 0 ? std::int64_t{9'223'372'036'854'775'807LL} : cutoff;
              statement  stmt;
              if (!stmt.prepare("DELETE FROM session WHERE id IN (SELECT id FROM session WHERE time_updated < ? "
                                "ORDER BY time_updated DESC, id DESC LIMIT -1 OFFSET ?)"))
              {
                  return false;
              }
              bind_int(stmt.ptr, 1, effective);
              bind_int(stmt.ptr, 2, static_cast<std::int64_t>(keep));
              return stmt.done();
          },
          error);
    }

    bool vacuum(std::string& error) {
        std::scoped_lock const lock(g_mutex);
        if (!ensure_open_locked(error)) {
            return false;
        }
        if (!exec_locked("VACUUM")) {
            error = "state: vacuum failed: " + sqlite_error();
            return false;
        }
        return true;
    }

} // namespace dana::state
