---
name: session
description: The unified SQLite state store (dana.db) — sessions/turns/segments, the facts timeline, forking/branching, workspaces/tabs, blobs and migrations. Start here for any state work.
---

# Session Store (`dana.db`)

The single durable state store for dana. Everything that is *state* — not
config, not a regenerable cache — lives in one SQLite database behind one
gateway module. No other module opens the database, builds a state path, or
writes a state file.

## Location and lifecycle

- `$PROMPT_STATE_DIR` if set, else `$XDG_STATE_HOME/prompt`, else
  `~/.local/state/prompt`. (`PROMPT_HISTORY_DIR` is a legacy alias for the same
  root.) The database is `<root>/dana.db`.
- `PRAGMA journal_mode=WAL`, `synchronous=NORMAL`, `foreign_keys=ON`,
  `busy_timeout=5000`.
- One process-wide connection owned by `core/state`.
- Writes use `BEGIN IMMEDIATE`; that is the one global write lock. Keep
  transactions short. Reads are plain queries and see a consistent snapshot.
- Schema version in `PRAGMA user_version`; ordered, idempotent migrations are
  recorded in `migration`.

## Model

A **session** is a conversation. A **turn** is one user submission — the same
thing the old history called a run. A turn owns **segments** (one per
prompt/sink in a chain) and **messages/parts** (the AI transcript, tool calls,
and TUI events). Turns form a tree via `parent_id`; named **branches** point at
a head turn. A session may also point at a parent session and a fork boundary.

Nothing cumulative is duplicated. A turn stores only its input, output delta,
facts delta and new messages. The full context, facts and message list are
reconstructed by walking the branch and folding with the recorded merge rule.

## Schema

```sql
PRAGMA journal_mode = WAL;
PRAGMA synchronous = NORMAL;
PRAGMA foreign_keys = ON;
PRAGMA busy_timeout = 5000;

CREATE TABLE migration (
  id TEXT PRIMARY KEY,
  time_completed INTEGER NOT NULL
);

CREATE TABLE project (
  id TEXT PRIMARY KEY,
  worktree TEXT NOT NULL,
  vcs TEXT,
  name TEXT,
  time_created INTEGER NOT NULL,
  time_updated INTEGER NOT NULL,
  time_archived INTEGER
);

CREATE TABLE project_directory (
  project_id TEXT NOT NULL REFERENCES project(id) ON DELETE CASCADE,
  directory TEXT NOT NULL,
  strategy TEXT,
  time_created INTEGER NOT NULL,
  PRIMARY KEY (project_id, directory)
);

CREATE TABLE session (
  id TEXT PRIMARY KEY,
  project_id TEXT NOT NULL REFERENCES project(id) ON DELETE CASCADE,
  parent_id TEXT REFERENCES session(id),
  fork_session_id TEXT REFERENCES session(id),
  fork_boundary TEXT,
  kind TEXT NOT NULL,              -- 'cli' | 'tui'
  directory TEXT NOT NULL,
  title TEXT,
  provider TEXT,
  model TEXT,
  agent TEXT,
  metadata TEXT,                   -- JSON
  cost REAL DEFAULT 0 NOT NULL,
  tokens_input INTEGER DEFAULT 0 NOT NULL,
  tokens_output INTEGER DEFAULT 0 NOT NULL,
  time_created INTEGER NOT NULL,
  time_updated INTEGER NOT NULL,
  time_archived INTEGER
);
CREATE INDEX session_project_time   ON session(project_id, time_updated DESC);
CREATE INDEX session_directory_time ON session(directory, time_updated DESC);
CREATE INDEX session_parent         ON session(parent_id);

CREATE TABLE turn (
  id TEXT PRIMARY KEY,
  session_id TEXT NOT NULL REFERENCES session(id) ON DELETE CASCADE,
  parent_id TEXT REFERENCES turn(id),
  seq INTEGER NOT NULL,
  ts INTEGER NOT NULL,
  kind TEXT NOT NULL,              -- 'chain' | 'chat' | 'child'
  input TEXT,
  output TEXT,
  merge TEXT,                      -- append | replace | clear | ...
  facts_delta TEXT,                -- JSON {set, unset}
  exit INTEGER,
  incomplete INTEGER DEFAULT 0 NOT NULL,
  redacted INTEGER DEFAULT 0 NOT NULL,
  output_bytes INTEGER DEFAULT 0 NOT NULL,
  time_created INTEGER NOT NULL,
  time_updated INTEGER NOT NULL,
  UNIQUE (session_id, seq)
);
CREATE INDEX turn_session_seq ON turn(session_id, seq);
CREATE INDEX turn_ts          ON turn(ts DESC);
CREATE INDEX turn_parent      ON turn(parent_id);

CREATE TABLE branch (
  session_id TEXT NOT NULL REFERENCES session(id) ON DELETE CASCADE,
  name TEXT NOT NULL,
  head_turn_id TEXT REFERENCES turn(id),
  time_created INTEGER NOT NULL,
  time_updated INTEGER NOT NULL,
  PRIMARY KEY (session_id, name)
);

CREATE TABLE segment (
  turn_id TEXT NOT NULL REFERENCES turn(id) ON DELETE CASCADE,
  idx INTEGER NOT NULL,
  name TEXT,
  role TEXT,
  args TEXT,                       -- JSON array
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

CREATE TABLE message (
  id TEXT PRIMARY KEY,
  session_id TEXT NOT NULL REFERENCES session(id) ON DELETE CASCADE,
  turn_id TEXT REFERENCES turn(id),
  role TEXT NOT NULL,              -- user | assistant | tool | system
  seq INTEGER NOT NULL,
  data TEXT NOT NULL,              -- JSON
  time_created INTEGER NOT NULL,
  time_updated INTEGER NOT NULL,
  UNIQUE (session_id, seq)
);
CREATE INDEX message_session_seq ON message(session_id, seq);
CREATE INDEX message_turn        ON message(turn_id);

CREATE TABLE part (
  message_id TEXT NOT NULL REFERENCES message(id) ON DELETE CASCADE,
  session_id TEXT NOT NULL REFERENCES session(id) ON DELETE CASCADE,
  ordinal INTEGER NOT NULL,
  type TEXT NOT NULL,
  call_id TEXT,
  data TEXT NOT NULL,              -- JSON
  time_created INTEGER NOT NULL,
  time_updated INTEGER NOT NULL,
  PRIMARY KEY (message_id, ordinal)
);

CREATE TABLE facts_entry (
  session_id TEXT NOT NULL REFERENCES session(id) ON DELETE CASCADE,
  turn_id TEXT NOT NULL REFERENCES turn(id) ON DELETE CASCADE,
  key TEXT NOT NULL,
  value TEXT,
  removed INTEGER DEFAULT 0 NOT NULL,
  time_created INTEGER NOT NULL,
  PRIMARY KEY (turn_id, key)
);

CREATE TABLE facts_state (
  session_id TEXT PRIMARY KEY REFERENCES session(id) ON DELETE CASCADE,
  epoch_start INTEGER NOT NULL,
  through_seq INTEGER NOT NULL,
  initial_values TEXT NOT NULL,    -- JSON
  current_values TEXT NOT NULL     -- JSON
);

CREATE TABLE blob (
  hash TEXT PRIMARY KEY,
  mime TEXT NOT NULL,
  bytes INTEGER NOT NULL,
  data BLOB NOT NULL,
  time_created INTEGER NOT NULL
);

CREATE TABLE blob_ref (
  session_id TEXT NOT NULL REFERENCES session(id) ON DELETE CASCADE,
  turn_id TEXT,
  hash TEXT NOT NULL REFERENCES blob(hash) ON DELETE CASCADE,
  seq INTEGER NOT NULL,
  PRIMARY KEY (session_id, hash, seq)
);

CREATE TABLE stash (
  id TEXT PRIMARY KEY,
  name TEXT NOT NULL,
  scope TEXT,
  directory TEXT,
  data TEXT NOT NULL,              -- JSON snapshot
  time_created INTEGER NOT NULL,
  time_updated INTEGER NOT NULL,
  UNIQUE (scope, name)
);

CREATE TABLE ai_conversation (
  provider TEXT NOT NULL,
  scope TEXT NOT NULL,             -- terminal scope or ''
  kind TEXT NOT NULL,              -- 'chat' | 'debate' | 'last'
  data TEXT NOT NULL,              -- JSON
  time_created INTEGER NOT NULL,
  time_updated INTEGER NOT NULL,
  PRIMARY KEY (provider, scope, kind)
);

CREATE TABLE workspace (
  directory TEXT PRIMARY KEY,
  open TEXT NOT NULL,              -- JSON array of session ids
  active TEXT,
  time_updated INTEGER NOT NULL
);

CREATE TABLE kv (
  key TEXT PRIMARY KEY,
  value TEXT NOT NULL,
  time_created INTEGER NOT NULL,
  time_updated INTEGER NOT NULL
);
```

`message.data` is JSON. ACP/TUI messages normally carry `{"text": ...}`; chain
turns also store `kind` (`assistant` | `output` | `context`) and `context` (the
full chain context after the turn). The TUI shows the per-turn `text` delta while
`restore_chain` replays `context`, so reloading a chain session does not repeat
the whole context on every row.

Empty sessions are never stored: `acp::save` drops a record with no history and
no provider messages (and removes any stale row), so opening a tab only becomes
durable once it has content. `state::remove_empty_sessions` clears rows left by
older builds at TUI startup, and the TUI workspace only remembers ids that still
load.

## Facts timeline

Facts are key/value strings. A turn stores `facts_delta`
`{"set": {...}, "unset": [...]}`; a segment may store a finer delta; a tool
call appends another delta. `facts_state` caches the active branch's full
values. Recover at a point by taking the nearest snapshot at or before the
turn, then replaying deltas along the branch. `removed` is a tombstone, so a
key can disappear without losing history.

## Forking and branching

- In-session branch: `turn.parent_id` + `branch(session_id, name, head_turn_id)`.
- Session fork: `session.fork_session_id` + `session.fork_boundary` (turn id),
  or `parent_id` for subagents. Shared ancestors are read through the origin
  instead of copied.
- Switching a branch changes which head reconstruction walks from.

## Blobs

Large immutable payloads (long outputs, attachments, images) are stored once in
`blob(hash, mime, bytes, data)` and referenced by `blob_ref`. The hash is the
content address, so identical data is stored once. Small text stays inline.

## Directories and workspaces

- `project` / `project_directory` group a git worktree and its directories.
- `session.directory` is the absolute working directory; session lists filter
  by it (and by project) by default.
- `session.title` is a deterministic, editable label derived from the first
  user submission (`text::title_from_input`): leading `.prompt`/flag tokens are
  dropped, whitespace is collapsed, and long titles truncate at a word boundary.
  `create_session` preserves an existing title when the incoming one is empty,
  so a re-save from a transcript never erases a rename.
- `workspace(directory, open, active)` remembers which session tabs were open
  and which was active per directory; the TUI restores it on start.

## What lives here

- History runs (turns/segments) — replaces `runs/*.md`.
- ACP sessions (messages/parts/facts/state) — replaces `acp/*.json`.
- TUI command history — derived from `turn.input`; no separate file.
- Stashes — `stash`.
- AI conversation state and terminal "last provider" — `ai_conversation`, `kv`.
- Open tabs / active session per directory — `workspace`.
- Retention metadata and migrations.

## What does not live here

- Config: `~/.config/prompt/*`, project `.prompt/*`, `acp.json`, `mcp.json`,
  policy, prompt files, functions, `.env`. Config stays human-editable files.
- Caches: `$XDG_CACHE_HOME/prompt/*`, `tse`, symbol indexes, read caches.
- Installed data: `$XDG_DATA_HOME/agents/skills`.

## API (`core/state`)

`open`/`close`, `transaction(fn)`, `create_session`, `load_session`,
`list_sessions(filter)`, `set_session_title`, `backfill_titles`,
`append_turn`, `append_segment`, `append_message`, `branch`, `fork_session`,
`facts_at`, `set_facts_delta`, `stash_*`, `ai_conversation_*`,
`workspace`/`set_workspace`, `purge`, `vacuum`.

## Rules

- Only `core/state` includes `<sqlite3.h>` and builds state paths.
- Never store config in the DB; never store state in config files.
- Every write goes through `transaction`.
- Migrations are append-only and idempotent.
- Tests use a temp DB or `:memory:`; never the real store.
