---
name: Agent Loop and Path Aliasing
description: The dana .ai.loop agentic session (driver, session setup, tool execution, first message, budgets, output) and the path-aliasing layer (.paths.hide/.paths.reveal, runtime/alias) used by AI sinks.
---

# Agentic loop (`.ai.loop`, `.ai.<provider>.loop`, `.chat.<provider>.loop`)

Companion skills: `tool-calling`, `sinks`, `agentic-chains`.

`.ai.loop` is the sink that turns one AI turn into a whole working session: it
sends the task, runs the tool calls in the answer, feeds the `### Tool:` results
back and repeats until the model answers without a call. `.ai.<provider>.loop`
is the same executor with the provider baked into the prompt name
(`.chat.gap.loop`, `.chat.dseek.loop`, …); `.ai.loop [PROVIDER]` takes it as a
leading argument or `--provider`. A `.chat.*` loop drives the browser session;
the matching `.ai.*` loop talks to the vendor's API (`ai.loop gap-api` or
`.ai.gap.loop`).

- **Three pieces, each independently testable.** `ai/agent_loop.{hpp,cpp}`
  is the pure driver (`run_agent_loop`): everything with a side effect is
  injected (`turn`, `run_tools`, `run_native_tools`, `after_turn`, `status`), so
  it is unit-tested with no provider (`tests/unit/test_agent_loop.cpp`).
  `ai/sink_session.{hpp,cpp}` is the setup half the plain `.ai.*` sink and the
  loop share (`prepare_sink`, `open_sink_session`, `make_turn_options`,
  `save_sink_state`), so provider resolution, `--print-prompt`/`--list`/
  `--print-session`, session loading, model resolution, resume state and the
  terminal-scope save cannot drift apart. `runtime/tool_exec.{hpp,cpp}` is the
  execution half: `tool_exec::execute` is the single per-call path (validate,
  authorize, run, validate output, build a typed `tool_result`), and
  `run`/`run_calls` are the text/native batch wrappers that fold results into
  `### Tool:` blocks. `.tools.run` and the loop both use it.
- **Two transports.** An API provider that advertises `native_tools` gets the
  catalog as structured `tools` and returns `turn_result.calls`; the loop runs
  them through the same executor and appends `role: tool` messages
  (`conversation::append_tool_results`). A chat provider (or an API model without
  tool support) gets the text catalog and the `### Tool:` protocol. Both feed
  one orchestration step, so repeat detection, the call budget, the
  read-before-edit guard, clang-tidy recheck and `--verify` apply equally.
- **The first message** (`build_agent_message`) carries the agent preamble, the
  working directory and git root, the `.tools --for chat` catalog (read, grep,
  glob, files, edit, write, cli, run — plus `clang-tidy`/`nolint` in a
  `.clang-tidy` session), the project's `AGENTS.md` (opt-in with
  `--agents`) and the chain context under `# Task`. The chat catalog is sent
  **once per session**; a resumed session gets only the task plus a compact
  `## Tools (updated)` block when the catalog fingerprint changed. The native
  transport advertises tools structurally and never re-sends the prose catalog.
  Later turns carry only the tool results, so the conversation stays coherent
  and the task is not re-sent.
- **Path hiding.** By default the real workspace paths are replaced with a
  stable placeholder (`runtime/alias.hpp`): the header shows
  `/prompt-ws-<hash>/…`, the assembled message is hidden, every tool call is
  revealed before it runs and its `### Tool:` result is hidden again, and the
  final answer (or transcript) is revealed. `--real-paths` sends the real paths.
  `--print-prompt` prints the hidden message plus one stderr line mapping the
  placeholder to the real root. The saved chat keeps the hidden form, and the
  stable placeholder keeps a later `.ai.reply` coherent.
- **Approval.** Read-only tools (`read`, `grep`, `glob`, `files`) run freely.
  `edit` and `write` are allowed when their target path resolves inside the git
  root and ask outside it. `cli` is checked as the command it will run (a plain
  `cli` argv is unwrapped; a compound shell command falls back to asking for
  `cli` itself), so the built-in read-only allowlist applies to `git status`,
  `rg`, `find`, and so on. `run` asks. `--yes` turns asks into allows but never
  overrides a deny. A deny or a cancelled ask always aborts, whatever
  `--on-error` says.
- **Budgets.** `--max-turns N` (25), `--max-calls N` per turn (64, excess calls
  are dropped with a note), `--tool-head N` (400) and `--tool-bytes N` (64 KiB)
  truncate each result so one big read cannot poison the context. Reaching
  `--max-turns` while the model is still calling tools is not an error: it is
  reported on stderr and the last answer is kept. `--context-tokens N` sets the
  model context window used by compaction (`0` disables it) and
  `--reserve-tokens N` (4096) is the completion budget kept free; the transcript
  is compacted before every send (`ai/compaction.*`), whole tool-call/result
  units at a time, never orphaning a result.
- **Token economy.** Everything the loop replays is kept small: a tool result is
  the compact `### Tool: <name>` block (no input echo, no `Status: ok`), the
  per-turn prefix is two lines, `read` numbers every line so `edit` can name a
  `line`/`end` range instead of repeating the old text, and a `{"calls": [...]}`
  block batches several calls while a later item inherits `tool` and
  `path`/`file` from the previous one.
- **Read-before-edit and repeat detection.** A repeated batch is skipped
  *before* it runs, and a `read` call's repeat key includes the file's current
  size/mtime, so re-reading a file that changed is never mistaken for a repeat
  (an unchanged re-read still is). The loop also refuses a blind line edit
  (`--line` without `expect`/`old`) to a file it has not read, or whose content
  changed since the read, and feeds back "read it again, or pass
  `expect`/`old`"; self-validating edits (`--old`, or `--line` + `--expect`) are
  always allowed. A batch that fails entirely is not remembered, so a corrected
  or transient retry is not skipped.
- **clang-tidy sessions.** `.clang-tidy` publishes `keys::tool_extra`
  (`clang-tidy\nnolint`) and `keys::clang_tidy_baseline` (the diagnostics it
  reported, round-tripped through `diagnostics::to_text`/`parse`); the legacy
  `keys::clang_tidy` marker is still honoured. The catalog's `tool_extra` /
  `tool_exclude` facts (and each tool's `tool_available_fn`) add the two
  clang-tidy-only tools to the catalog (a plain session excludes them, so no
  tool with no build database behind it is advertised) and, after any
  `edit`/`write`/`nolint` batch, re-runs `clang-tidy` read-only on the edited
  C/C++ files. Only the difference against the baseline is fed back
  (`diagnostics::diff` + `format_change`), and the baseline is updated in place,
  so the model neither spends a turn asking for a full re-run nor trusts a
  diagnostic the edit already removed. `--verify CMD` independently re-runs
  `CMD` (via the `cli` tool) after an edit and feeds back its output.
- **Output and resume.** Streamed turns are display-only (the engine's styled
  frames never reach the chain); the final context is the last answer, or the
  whole loop with `--transcript`. The chat is saved through `save_sink_state`,
  so a later `.ai.reply` continues it. API providers also persist the canonical
  structured transcript (assistant `tool_calls` + `role: tool` results) in
  `conversation_record.messages`; resume repairs an interrupted turn and never
  re-executes an already-answered call id. `--print-prompt` is the offline dry
  run (it prints the assembled first message before any session is opened). The
  mapping is published as `keys::path_alias`, so a later `.ai.reply` hides its
  instruction and reveals the answer.
- **Tests.** `tests/unit/test_agent_loop.cpp` (turn order, the tool feedback prompt,
  the no-call stop, exhaustion, failure, truncation) and `tests/unit/test_alias.cpp`
  (the mapping itself).

# Path aliasing (`runtime/alias.*`, `.paths.hide`, `.paths.reveal`)

The AI-facing path layer: real absolute paths are replaced with a stable,
non-existent placeholder directory and translated back when the model names a
file. `runtime/alias.{hpp,cpp}` is the reusable mechanism; `.ai.loop` builds a
table for its workspace, and `.paths.hide` publishes one for every later
`.ai.*` sink.

- **The placeholder** is `/prompt-ws-<12 hex>` where the hash is FNV-1a over the
  normalized canonical path (`weakly_canonical`). It is stable per project (a
  resumed `.ai.reply` chat keeps working) and unique per path; a directory that
  happens to exist is re-hashed with a counter salt.
- **The mapping** is root + relative structure: `show_path(/a/b/src/x.cpp)` is
  `/prompt-ws-<hash>/src/x.cpp`. `hide()` replaces the longest matching form
  first and only at path-component boundaries (`/a/b` matches `/a/b` and
  `/a/b/c`, never `/a/bc` or `/a/b.txt`); `reveal()` is the inverse.
- **Sanitized spellings.** The dispatcher's sanitizer rewrites
  `$HOME/Projects/x` to `x`, so `for_environment` also registers that form as a
  hide-only entry. A bare basename only matches when a `/` follows, so prose is
  never rewritten.
- **`workspace_header(cwd, git_root, table)`** collapses to one
  `Working directory (git root): …` line when the two are the same directory.
- **`keys::path_alias`** carries the table as a length-prefixed list of
  (real, shown) pairs (`encode`/`decode`), so any path bytes survive.
- **`.paths.hide [PATH…]`** is a silent sink: it rewrites the context in place
  (nothing printed or copied), maps the working directory and git root
  automatically plus any PATH arguments, and publishes the fact.
  **`.paths.reveal`** is the inverse transform, using the fact an earlier
  `.paths.hide` published. Every `.ai.*` sink reads the fact: it hides the
  context it sends and reveals the answer it gets back (`--print-prompt` keeps
  the hidden form, since that is exactly what would be sent).

Tests: `tests/unit/test_alias.cpp` (boundaries, round-trip, stable/non-existent
placeholders, the header, the codec, the environment mapping).
