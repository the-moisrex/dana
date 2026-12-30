---
name: session
description: The unified SQLite state store (dana.db) — sessions/turns/segments, the facts timeline, forking/branching, workspaces/tabs and migrations. Start here for any state work.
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
tool/sink in a chain) and **messages/parts** (the AI transcript, tool calls,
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

CREATE TABLE session (
  id TEXT PRIMARY KEY,
  project_id TEXT NOT NULL REFERENCES project(id) ON DELETE CASCADE,
  parent_id TEXT REFERENCES session(id),
  fork_session_id TEXT REFERENCES session(id),
  fork_boundary TEXT,
  kind TEXT NOT NULL,              -- 'cli' | 'tui' | 'ai' | 'ai-debate'
  directory TEXT NOT NULL,
  title TEXT,
  provider TEXT,
  model TEXT,
  agent TEXT,
  metadata TEXT,                   -- JSON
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
  facts_delta TEXT,                -- JSON {set, unset}
  exit_code INTEGER,
  status INTEGER NOT NULL DEFAULT 0, -- 0 running | 1 completed | 2 interrupted
  time_created INTEGER NOT NULL,
  time_updated INTEGER NOT NULL,
  argv TEXT,                       -- JSON array
  cwd TEXT,
  terminal_sid INTEGER DEFAULT 0 NOT NULL,
  terminal_tty TEXT,
  agent TEXT DEFAULT '' NOT NULL,
  UNIQUE (session_id, seq)
);
CREATE INDEX turn_ts     ON turn(ts DESC);
CREATE INDEX turn_parent ON turn(parent_id);

CREATE TABLE segment (
  turn_id TEXT NOT NULL REFERENCES turn(id) ON DELETE CASCADE,
  idx INTEGER NOT NULL,
  name TEXT,
  role TEXT,
  args TEXT,                       -- JSON array
  body TEXT,                       -- JSON array
  merge TEXT,
  status TEXT,
  text TEXT,
  input TEXT,
  emitted INTEGER DEFAULT 0 NOT NULL,
  redacted INTEGER DEFAULT 0 NOT NULL,
  original_bytes INTEGER DEFAULT 0 NOT NULL,
  PRIMARY KEY (turn_id, idx)
);

CREATE TABLE message (
  id TEXT PRIMARY KEY,
  session_id TEXT NOT NULL REFERENCES session(id) ON DELETE CASCADE,
  role TEXT NOT NULL,              -- user | assistant | tool | system
  seq INTEGER NOT NULL,
  data TEXT NOT NULL,              -- JSON
  time_created INTEGER NOT NULL,
  UNIQUE (session_id, seq)
);

CREATE TABLE stash (
  name TEXT NOT NULL,
  scope TEXT NOT NULL,
  directory TEXT,
  data TEXT NOT NULL,              -- JSON snapshot
  time_created INTEGER NOT NULL,
  time_updated INTEGER NOT NULL,
  PRIMARY KEY (scope, name)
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

CREATE TABLE permission (
  project_id TEXT NOT NULL,
  action TEXT NOT NULL,
  resource TEXT NOT NULL,
  time_created INTEGER NOT NULL,
  time_updated INTEGER NOT NULL,
  PRIMARY KEY (project_id, action, resource)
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
`{"set": {...}, "unset": [...]}`; a tool call appends another delta. Recover
at a point by replaying deltas along the turn-parent chain.

## Forking and branching

- In-session branch: `turn.parent_id`.
- Session fork: `session.fork_session_id` + `session.fork_boundary` (turn id),
  or `parent_id` for subagents. Shared ancestors are read through the origin
  instead of copied.

## Directories and workspaces

- `project` groups sessions under a worktree.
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
- ACP sessions (messages/facts) — replaces `acp/*.json`.
- TUI command history — derived from `turn.input`; no separate file.
- Stashes — `stash`.
- AI conversation state and terminal "last provider" — `kv`.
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
`append_turn`, `append_segment`, `append_message`,
`facts_at`, `set_facts_delta`, `stash_*`,
`workspace`/`set_workspace`, `purge`, `vacuum`.

## Rules

- Only `core/state` includes `<sqlite3.h>` and builds state paths.
- Never store config in the DB; never store state in config files.
- Every write goes through `transaction`.
- Migrations are append-only and idempotent.
- Tests use a temp DB or `:memory:`; never the real store.
