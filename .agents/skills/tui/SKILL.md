---
name: tui
description: Work on dana-tui, the native C++ terminal UI under tui/. Covers the ACP client/agent split, chain mode (.note/.reply), the cell screen and element layout, the app model/view, input handling, autocomplete, and the test workflow.
---

# TUI — `dana-tui`

`dana-tui` is a native C++ terminal UI for the Dana agent. It lives mostly in
`tui/` and spawns `prompt --acp-agent` as a child, speaking newline-delimited
JSON-RPC 2.0 (ACP) over its stdio. The UI links the shared `dana_lib` engine like
the other executables (it uses core helpers such as `fs::short_path` and the ACP
protocol types); the session itself still goes through the child process, so the
UI never drives the engine in-process.

Companion skills: `tool-development` (build/lint/tool registration),
`chain-contract` (basic_context/facts), `sinks`, `tool-calling`, `agents`,
`ui-components` (component/action rendering and ACP wire shape).

## Build, run, test

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build -j 16
cmake -S . -B build-debug -DCMAKE_BUILD_TYPE=Debug && cmake --build build-debug -j 16
ctest --test-dir build-debug -R 'tui|acp' --output-on-failure   # fast subset
ctest --test-dir build-debug                                    # full suite
clang-format -i $(git diff --name-only -- '*.cpp' '*.hpp')
```

Run it:

```bash
./build/dana-tui                      # chain mode (default)
./build/dana-tui --provider gap       # drive a provider directly
```

`prompt --tui` is the installed entry point; `dana-tui` is the standalone
binary. Both end up in `bin/` via the `prompt` install component.

## Source layout (dependency order)

```
tui/types.hpp            colors, styles, cells, rects, key/mouse events
tui/utf8.cpp             encode/decode/width helpers
tui/text.{hpp,cpp}       styled spans/lines, wrap_lines
tui/markdown/            Markdown block/inline renderer + themed palette
tui/screen/              double-buffered cell grid + diffing renderer
tui/ui/theme.{hpp,cpp}   palette + style helpers
tui/ui/element.{hpp,cpp} box/text/fill/spacer layout tree, layout() + paint()
tui/ui/input.{hpp,cpp}   composer buffer: cursor, word motion, history
tui/ui/fuzzy.{hpp,cpp}   subsequence matcher for autocomplete/palette
tui/terminal/            raw mode, alt screen, resize pipe, key parser
tui/acp/client.{hpp,cpp} spawn `prompt --acp-agent`, JSON-RPC, callbacks
tui/app/app.{hpp,cpp}    model + update + view (the whole UI)
tui/main.cpp             CLI parsing, poll loop
```

`types.hpp` is the bottom of the graph; nothing there knows about the engine.

## View-host redesign (in progress)

The TUI is migrating from component-specific render switches to a generic
`ui::view` host. Target ownership:

- **Components/server** own semantics and `render_view`.
- **TUI view host** owns measurement, layout, painting, hit testing, focus,
  scroll, and local fold state.
- **TUI app** keeps transport, session state, transcript semantics
  (`entry_kind`, IDs, revisions), commands, overlays, and composer.

Target flow:

```text
ACP component update { view, viewVersion, id, revision, op }
  -> decode_view() -> ui::view
  -> measure/layout with host_state (fold/focus/selection)
  -> paint via theme role mapping
  -> hit regions -> local fold toggle or session/action
```

Rules and gotchas:

- `tui/app/render/` must not mention component kinds (`markdown`, `file`,
  `table`, `tool_call`, `thought`, ...). It only lays out and paints views.
- Do not build a second layout engine. Reuse or evolve `tui/ui/element`
  (`box`/`text`/`fill`/`spacer`, `layout()`, `paint()`); avoid having both
  `element` and a parallel view layout engine long-term.
- Layout must consume interaction state (fold expansion, focus, selection).
  Painting should paint the computed layout; it must not decide which fold
  children exist.
- Cache laid-out/rendered entries immediately, not in a late cleanup phase:
  key by entry id, content revision, width, and layout-state revision. Theme-only
  changes should repaint without relayout. Virtualize the transcript: only lay
  out/paint entries intersecting the viewport.
- Never store raw `ui::view const*` in cached layout trees; use an owned
  snapshot or stable node indices.
- Host owns the fold disclosure indicator (`▸`/`▾`) and toggle hit region;
  server headers do not hardcode it. Fold state survives replacement/resize.
- Keep `entry_kind` and semantic metadata in the app model for reload, export,
  search, copy, tool lifecycle, and streaming aggregation; only remove it from
  the renderer.
- Keep legacy component/text rendering as a fallback until all live and
  persisted paths emit views. Do not delete `render_markdown` before then.
- Composer, status bar, palette, overlays, and fuzzy completion stay local TUI
  code. Do not force them into `ui::view`; input editing is not a wire widget.
- Legacy text heuristics move to a compatibility adapter
  (`ui/document/legacy_output`), not a second canonical pipeline. Prefer typed
  component output from tools.
- Unknown/malformed views must fall back safely (plain text) and never crash or
  emit control sequences.

Migration checklist (see `ui-components` skill for the full phase list):

- [ ] Phase 0: baseline snapshots and perf/streaming baselines.
- [ ] Phase 1: neutral `ui::view` + codec.
- [ ] Phase 2: TUI view host (measure/layout/paint, cache, virtualization).
- [ ] Phase 3: one complete ACP view slice with legacy fallback.
- [ ] Phase 4: identity/revisions/streaming/action lifetime.
- [ ] Phase 5: Markdown migration; delete TUI Markdown renderer only after
  fallback paths are gone.
- [ ] Phase 6: file/fold/action proving case.
- [ ] Phase 7: tables/listings/tool output; remove TUI output heuristics.
- [ ] Phase 8: generic transcript rendering; keep app semantics.
- [ ] Phase 9: cleanup; composer/overlays remain local.

## Two modes

- **Chain mode** (default, `--chain` passed to the agent). The composer is a
  Dana prompt script. `.ai.*` / `.chat.*` / `.reply` act; any other line is
  treated as `.note "<text>"` (context only). Nothing is sent to a provider
  unless an actor runs.
- **Provider mode** (`--provider NAME`). The composer is a normal chat message
  and the agent drives that provider; native tools are available.

`app_options.provider.empty()` is what distinguishes them in the UI.

## Main loop (`tui/main.cpp`)

Single-threaded `poll()` over three fds: stdin, the ACP child's stdout, and the
resize pipe. Each iteration: `ui.render(frame, ...)` then
`renderer.flush(...)`, then block up to ~33 ms. Input events go to
`ui.handle_key`; ACP bytes go to `client.poll(0)`; resize calls
`ui.on_resize()`. The loop exits on `Ctrl+C`/`Ctrl+D`, SIGTERM/SIGHUP, or the
child dying.

`render` is a pure view over the model; `handle_key`/`on_update` are the
update. Keep that split — don't paint from update code.

## ACP client (`tui/acp/client.*`)

- `spawn(argv, cwd, error)` → `initialize()` → `new_session()` /
  `load_session()` / `resume_session()` (restore state without replaying the
  transcript the TUI already rendered).
- `send_prompt(session, text, error)` starts a turn; `cancel()` stops it.
  Cancellation is polled during provider HTTP streaming/retry and while a chain
  child runs, so `Esc Esc` interrupts promptly instead of waiting for the turn.
- On exit while a turn is busy, `shutdown()` sends `cancel` instead of a
  blocking `session/close`, and `stop()` reaps the child with a short grace
  period before `SIGKILL`, so `Ctrl+D` cannot hang the TUI.
- `rename_session(id, title, error)` renames a live session through
  `session/rename`; the TUI falls back to `state::set_session_title` when the
  agent does not currently hold the session.
- `poll(timeout_ms)` drains stdout and dispatches callbacks.
- Callbacks: `set_on_update`, `set_on_permission`, `set_on_prompt_done`,
  `set_on_log`.
- `find_prompt_binary()` looks next to the executable, then on `PATH`.

`acp::update` is a flattened view of a `session/update` notification: `kind`,
`text`, `message_id`, `tool_call_id`, `title`, `name`, `status`, `raw`.

Update kinds the UI handles (`app::on_update`):

| kind | meaning |
| --- | --- |
| `agent_message_chunk` | streamed assistant text, merged by `message_id` |
| `agent_thought_chunk` | streamed reasoning, merged by `message_id` |
| `tool_call` / `tool_call_update` | tool entry + status/detail |
| `chain_script` | full accumulated prompt script (chain mode) |
| `chain_context` | newly added context delta (chain mode; notes only, not echoed) |
| `chain_output` | output of a non-actor tool (`.cli`, `.list`, …), shown to the user |

Streaming ids are only valid within the current prompt; `message_index_` and
`thought_index_` are cleared per turn so a reused id never merges into an old
entry.

## Chain mode (agent side, `acp/agent.cpp`)

- `tokenize_chain` splits a line respecting quotes.
- `display_chain_line` renders a submission for the script panel: a real chain
  keeps its tokens (quoted when needed); a bare message becomes
  `.note "<quoted>"`.
- `run_chain`:
  - If the first token is not a known `.prompt`, rewrite the whole line as
    `{"note", user_text}`.
  - Scan tokens in order. `.ai.*`/`.chat.*` set the last actor; `.reply`
    resolves it to the reply variant. `.reply` with no prior actor is a soft
    error.
  - Run the chain in-process through `dana::run_chain` with a `chain_scope`
    carrying the session id, reply actor/answer, active/published agent,
    policy grants, permission/question callbacks, cancellation and typed
    progress events. No child `prompt` process or environment variables are
    used. The previous chain facts are passed as `inherited_facts` and the
    resulting `effective_facts` are carried to the next submission (only the
    symbol facts `symbol.names`, `symbol.files`, `symbol.ranges` are persisted;
    turn-local facts such as `changes.none` must not leak).
  - Append the script line and the full output to session state, emit
    `chain_script` (whole script) and, when nothing acted, either
    `chain_context` (a note's delta, silent) or `chain_output` (`.cli`/`.list`
    output, shown as an assistant entry).
  - Persist user/assistant messages (and the chain turn) to the unified store.
- `restore_chain` rebuilds context, script, `last_actor`, `last_answer` and the
  carried chain facts from the durable session record on `session/load`.
- `session/reset` (custom ACP method) clears chain state and, in chain mode, the
  recorded history; persisting an empty record removes the stored session row.
  The TUI calls it on `Ctrl+L` and when closing the last tab so a cleared
  transcript neither replays the old script nor returns on restart. If the
  agent does not hold the session yet (a restored, never-resumed tab), the TUI
  removes the stored row directly and opens a fresh session.

`tools/reply.cpp` resolves `scope->reply_actor` to
`ai.reply`/`chat.reply`; see the `sinks` skill.

## Rendering

- `screen` is a `width*height` cell grid. `renderer::flush` diffs against the
  previous frame and emits only changed cells; `detect_color_mode()` picks
  truecolor/256/16. Flush disables terminal autowrap (`?7l`/`?7h`) while
  painting, so even the bottom-right cell can be written without scrolling (it
  is painted like any other cell; skipping it used to leave a hole in the
  background). `renderer::invalidate()` drops the baseline; the app sets `redraw_`
  whenever `scroll_` changes and `main` invalidates before flushing, so a
  scrolled view is repainted from scratch (no stale lines).
- **stdout is non-blocking.** `terminal_session::start` sets `O_NONBLOCK` on
  stdin, and a tty usually shares one open file description across fds 0/1/2, so
  stdout inherits it. A plain `write()` can therefore return `EAGAIN` halfway
  through a frame; dropping the rest leaves the bottom of the screen blank.
  `renderer::flush` and `terminal_session::write_all` retry after `poll(POLLOUT)`
  so a frame is always written in full.
- `main` calls `term.refresh_size()` every frame (a cheap `TIOCGWINSZ`) so a
  missed `SIGWINCH` cannot leave the view stuck at a stale height.
- `element` is a layout tree. `height > 0` / `width > 0` is fixed; `0` is flex.
  `layout()` assigns rects, `paint()` draws. `text` nodes carry
  `std::vector<styled_line>`.
- `wrap_lines` splits on display columns at the last space (hard-splits long
  words). It **drops leading spaces**, so a pre-padded block re-wrapped by
  `paint_text` loses its padding — that is why the transcript body sets
  `body.wrap = false` and does its own wrapping.
- `markdown_lines` is gone; `tui/markdown/` owns Markdown. `render_markdown`
  handles ATX/setext headings, fenced code (with a language label), unordered/
  ordered/task lists, blockquotes, horizontal rules, tables and inline
  code/emphasis/links. It returns lines already wrapped to the requested width;
  callers must paint without re-wrapping so list/quote/code indentation survives.
  `make_markdown_theme(theme, base)` maps the palette (headings use `accent`,
  links use `link`, quotes use `quote`, code uses `code_fg`/`code_bg`).
  Inline `<badge color="success">label</badge>` tags render as padded,
  bold-on-color badges (`success`, `error`, `warning`, `info`/`accent`,
  `neutral`/`muted`, `tool`; aliases like `danger`/`warn`/`red`/`green` work
  too, unknown colors fall back to `neutral`). Malformed tags stay literal.
  Table cells parse inline Markdown/badges, keep escaped pipes (`\|`) and pipes
  inside code spans in one cell, and wrap long cells to fit the width instead
  of truncating them. `render_inline` formats only inline spans
  (code/emphasis/links) and leaves block markers literal; user prose (including
  unwrapped notes) uses `render_markdown`, while chain commands starting with
  `.` stay verbatim.
- `push_block_line` preserves an explicit span background (so code blocks keep
  `code_bg`); it only falls back to the block background when a span has none.
- Theme (`ui/theme.*`): `bg`, `panel`, `surface`, `fg`, `muted`, `accent`,
  `user`, `assistant`, `tool`, `success`, `error`, `border`, `code_*`,
  `selection`, `thinking`. `surface_style()` is the raised chat/composer
  background.

### Transcript look

- Each chat block is full-width with the accent bar `▌` on the **left**, a
  2-cell inset, and a `surface` fill (`push_block_line`/`push_block`).
- Thought/tool/info/error entries use `push_inset` so they line up past the bar
  column, with no block background.
- A blank line separates a new `user` turn and an `assistant` reply from the
  user message it answers, so output never reads as part of the input block.
- **Input** is boxed: user messages and the composer carry the accent bar and
  `surface` fill. Command output renders in its own padded `surface` panel with
  a muted `┃` bar, blank top/bottom padding rows, inner padding, and a 2-cell
  outer margin on each side so the box does not span the full width. Assistant
  replies, thought/tool/info/error entries use `push_inset` (indented, no
  bar/background).
- Response footers (`Build · 1.1s`, …) are separated from the content above by
  one blank line.
- The composer is painted as a chat block too: accent `▌` on the **left**, a
  2-cell inset, a `surface` fill, and one blank padding line above and below the
  text (no border/title). Its cursor origin is column 3 and its wrap width is
  `width - 3`. That accent is intended to encode the active agent mode later.
  The composer grows up to 10 rows; past that the painted window scrolls so the
  cursor line stays visible (the first content line is view line 1, after the
  blank top padding).
- The status bar is a chat block as well: accent `▌`, a 2-cell inset, a `panel`
  fill, and one blank padding line above and below (three rows total). While a
  turn runs, a braille spinner and `working` sit on the **left**, before the
  capitalized agent badge. It also shows the provider/model (omitted in chain
  mode), the working directory, and — when the cwd is a git worktree — the branch, a
  compact change tally (`+added ~modified -deleted ?untracked`, or `clean`) and
  the last commit subject. The git snapshot is cached and refreshed at most
  every ~4 s, so libgit2 never runs on every frame.
- `push_block_line`/`push_inset` clip each span to the remaining width, so a
  wide table row or long word can never spill past the block edge.
- Chain output with tab-separated rows (`.list`) is rendered by `render_output`
  as a two-column Prompt/Description table with wrapped descriptions; other
  output falls back to Markdown. `.cli` output carries `plain` on the update
  (and in the timeline entry) and renders preformatted so each command-output
  line keeps its own row; the model-facing redaction legend is stripped from
  the local display.
- Foldable entries: `entry.expanded` is the fold state. Thinking starts folded
  (`▸ thinking · N lines`); tool details fold to a 6-line preview; a `.read`
  numbered listing folds its body to 8 lines while its `Read file …` header
  stays visible. `transcript_lines` fills `last_line_hits_` with the entry index
  of every painted row and marks the first row of a foldable entry as the
  click target. A no-drag left click toggles it, the right-click menu offers
  Expand/Collapse, and `Ctrl+E` toggles every fold. Previews are read-only.
- The script panel is only added when non-empty (a zero-height box would
  become flex and eat body space). Its lines use a 2-cell pad, no marker.
  A pure `.note …` line is shown without the `.note` wrapper and rendered as
  inline Markdown; real chain lines stay verbatim. Logical script lines are
  split on newlines only outside quotes, so a multiline quoted note stays one
  command (its whitespace is collapsed to one clipped preview row rather than
  leaking the closing quote or trailing off into the note tail). User-message
  entries (live, reloaded, and previewed) strip a `.note` wrapper the same way,
  so a plain message stored as `.note "…"` renders as prose/Markdown instead of
  script.

## App layer (`tui/app/app.*`)

Model: `transcript_` (vector of `entry`), `composer_` (`input`), `script_`,
`session_id_`, `provider_`, `model_`, `status_`, `busy_`, `scroll_`,
`max_scroll_`, completion state, overlays.

- `handle_key` → `handle_overlay_key` when an overlay is open, else
  `handle_chat_key`.
- `handle_chat_key`: mouse wheel, drag-select (copies on release), click-to-fold,
  `Ctrl+Home/End`, completion navigation, `Ctrl+P/N/O/M/L/C/D/E`, `Ctrl+R`
  history search, editing keys (Alt+Backspace and Ctrl+Backspace delete the
  word before the cursor), Enter send, Alt+Enter/Shift+Enter/Ctrl+J
  newline, Tab accept. Up on the first visual row
  recalls history (saving the draft); Down on the last row walks forward.
  `Ctrl+C` clears a non-empty composer, then cancels a running turn, then quits.
  A second `Esc` within ~500 ms interrupts the running turn (consecutive presses
  only; any other key resets the window).
- `submit()`: a `/command` runs a palette command; otherwise `send_prompt`.
- `on_update`: merges chunks into entries, updates tool entries, stores
  `chain_script`, ignores `chain_context`, and adds `chain_output` as an
  `output` entry (rendered unboxed).
- Persistence: the agent keeps a durable `timeline` in session metadata with
  user/assistant/thought/tool/output entries and persists it as tool calls and
  turns happen; `load_session_entries` prefers that timeline on reload (falling
  back to projected messages for older sessions), so tool calls, edits and
  output survive reopening.
- `render`: computes `max_scroll_`, clamps `scroll_`, lays out
  header/body/script/composer/status, paints, then draws overlays and the
  cursor. `layout` treats a height-0 child as flexible, so the header element is
  only added when `header_h > 0`; an empty header would otherwise take half the
  body and push the transcript into the middle.

### Autocomplete

`refresh_completions` picks a source from the token before the cursor:

- `/` at line start → palette commands.
- `@` → files (lazy `files_`, `files_loaded_`).
- Anything else in chain mode (a `.`/`-`/`+` token, or an argument of an open
  step) → the engine's whole-line completion, the same
  `prompt --complete-line <current> [prior…]` the shell calls. This covers
  tool names, a tool's own flags and its positional operands (`.skill tu`
  → skills, `.read tui/ma` → files, `.commit +appl` → options). The TUI has no
  engine headers, so `load_line_completions` asks the binary and parses
  `value<TAB>description`; the panel title follows the token (`tools`,
  `options`, `arguments`).
- Provider mode has no chain completion; only `/command` and `@file` apply.

Ordinary prose (no explicit step token) is not sent to the engine, so typing a
note does not spawn `prompt` on every keystroke.

`build_completions` renders a full-width panel above the composer with aligned
label/summary columns. Tab accepts, Up/Down move, Esc dismisses. A `directory`
candidate keeps the path open instead of appending a space.

### Overlays

Palette (`Ctrl+P`), help (`?`), permission request, sessions (`Ctrl+O`, read
from the unified `dana.db` session store and filtered to interactive sessions in
the current directory), models (`Ctrl+M`, via
`prompt ai.<provider> --list`), history (`Ctrl+R`), and rename. `build_*`
methods paint them centered. Moving the sessions cursor previews that session's
stored messages in the main transcript behind the overlay; Enter opens it as a
tab and `r` renames it. The list shows each session's stored title plus its age
and working directory. The preview renders a `Preview <title>` header and uses
the previewed session's mode for script-vs-Markdown styling, not the live
session's provider.

### Tabs and workspace

Each open conversation is a tab (`app::tab`): the live session id, its stored
title, its rendered transcript and scroll offset. `Ctrl+T`/`Ctrl+N` opens a new
session tab, `Ctrl+W` closes the active tab (on the last tab it resets the
session and clears the transcript instead of quitting), `Ctrl+Tab`/`Ctrl+Shift+Tab`
cycle (both kitty `CSI 9;5u`/`CSI 9;6u` and modifyOtherKeys sequences decode),
and the header draws a tab bar whenever tabs are open (the model line above it
was removed). The strip is a sliding window: `tab_first_` tracks the first
visible tab, `‹`/`›` mark hidden tabs, and the mouse wheel over the strip
scrolls it. Tabs are separated by spacing rather than `│`; the active tab uses a
`surface` pill. Each tab reserves a close slot that shows `×` only while the
pointer is over the tab (mouse reporting uses `?1003h` for hover motion), and a
trailing `+` button opens a new tab. Clicks are mapped through `tab_hits_` plus
`plus_begin_`/`plus_end_` (filled by `header_lines`) to activate, close, or add
a tab. Only a real button press acts on the strip (motion while dragging is
ignored), and the hit boxes are cleared after an action so a double-click in one
read cannot close a second tab. The window's `fits` check reserves room for the
overflow arrows and the `+` button, and the header text is painted with
`wrap = false`, so the strip always stays on one row and the hit boxes match the
painted cells. Only the active tab is
live in the agent; switching snapshots the current view and restores the target
(marking `needs_resume_` so the next tool calls `session/resume`). The open
tab ids and the active one are stored per directory in `workspace` and restored
on start, but only ids that still load are written: an unprompted tab is not a
stored session yet, so it is not remembered across restarts. `app::start` also
calls `state::remove_empty_sessions` to clear empty rows left by older builds.

### Agents

Each built-in agent is an ordinary node function (`plain` is a single turn with
no tools, `plan` is read-only, `build` has the full catalog); the
ACP agent drives the same `run_turn_driver` primitives as the built-in agents
and `.ai.<provider>.<agent>`. `Shift+Tab` (a bare `backtab` key with `mods == 0`) cycles the active agent;
`Ctrl+Shift+Tab` still means previous tab, so the two never collide. Each tab
remembers its agent (`app::tab::agent`) and the header/status bar paint an agent
badge in an agent-specific color. Presentation lives in the TUI, not the
registry: `agent_color_for` maps `plain`/`plan`/`build` to palette entries and
derives a stable mid-tone from a fixed FNV-1a hash of any other name. The badge
label is capitalized (`Build`, not `build`) and the status bar does not repeat
it as an `agent: …` message.

The ACP `initialize` response advertises the available agents (name, title,
description); `app::refresh_agents` replaces the seeded fallback list
(`plain`, `plan`, `build`) with that. `select_agent` calls `session/set_agent`
for a live session, and a tab that still needs a resume passes its agent on
`session/resume`. `session/new`/`load`/`resume` accept an optional `agent`, and
`dana-tui --agent NAME` seeds the starting agent (default `build`). The engine
applies the agent by rebuilding the conversation so the new tool set takes
effect, replaying the stored transcript to preserve it.

### Titles and rename

`app::start` calls `state::backfill_titles` once so sessions created before
titles existed get one from their first stored user message. The first real
submission in a new session also derives a title locally with
`text::title_from_input`, so the tab strip updates immediately; the agent sets
the same title when it records the tool. `Rename session` in the palette or
`r` in the sessions overlay opens the rename overlay (`input rename_`); Enter
commits through the ACP client for a live session or directly through
`state::set_session_title` otherwise. The tab title prefers the stored title
and falls back to the first user line.

### History

Command history is a per-directory frecency table in `tui/ui/history.*`:
`history_entry{text, uses, last_used}` (epoch ms), ranked by
`uses * 0.5^(age / 7d)`. It is persisted in the unified state store's `kv` table
under `history_storage_key(cwd)` (`tui.history.v1.<fnv64>`). On first load for a
directory (or a corrupt payload), `app::load_history` seeds usage counts from
the stored user messages of that directory's sessions, then persists them;
after that the kv record is authoritative, so usage survives the session window.
`record_history` increments `uses`, updates `last_used`, prunes to 500 entries,
persists, and rebuilds the composer order. Up/Down recall commands
chronologically by `last_used` (newest from `back()`), while the `Ctrl+R` overlay
fuzzy-searches with match quality first and frecency as the tie-break. Up/Down
move, Enter inserts, Esc closes, and Ctrl+R again cycles to the next match.

### Reloaded sessions

`load_session_entries` rebuilds a tab/preview transcript from
`state::session_messages`. Chain history stores each assistant turn twice: the
per-turn `text` delta for display and the full `context` for replay, plus a
`kind` (`assistant`, `output`, `context`). Tool output (`.list`, `.cli`) renders
through `entry_kind::output` so tables keep their columns, notes are skipped,
and AI answers render as Markdown. Old records without `kind`/`context` are
normalized on load: the turn kind is inferred from the preceding user command
and the cumulative context is reduced to its delta, so a reloaded chain session
does not repeat the whole context on every row.

## Input (`tui/terminal/*`)

`terminal_session` saves termios, enters raw mode + alt screen, and enables
bracketed paste. Mouse reporting is **on by default** (`app::start` calls
`set_mouse`) so the wheel scrolls and a left-button drag selects transcript
text; holding the drag above/below the body auto-scrolls a few rows per frame,
and on release the selection is copied with OSC 52, so it works without an
external clipboard helper. A right-click opens a small Copy selection / Copy
all / Clear selection menu at the pointer. The palette's "Mouse capture"
command toggles `?1002h`/`?1006h` at runtime to fall back to the terminal's own
selection. A self-pipe carries SIGWINCH. The key parser decodes CSI/SS3,
modifiers (`1;5A` = Ctrl+Up), bracketed paste, and SGR mouse (wheel is button
64/65, bit 32 marks a drag, button 2 is the right button). `terminal_session`
enables xterm modifyOtherKeys level 2 and the kitty keyboard protocol (flag 1)
so Shift+Enter arrives as a distinct key; the decoder maps both `CSI key;mod u`
and `CSI 27;mod;key ~` back to normal key kinds. Modifiers use the protocol's
`1 + bitmask` encoding, and caps/num lock bits are ignored (Kitty with Num Lock
on reports Ctrl+P as `CSI 112;133u`, not `CSI 112;5u`). Legacy fallbacks still work:
ESC CR is Alt+Enter, LF is Ctrl+J, and both insert a newline. Terminals that
cannot report modifiers send Shift+Enter as plain CR, so Ctrl+J is the portable
newline key there. Backspace has three spellings: DEL (`0x7F`) is plain
Backspace, BS (`0x08`, the legacy Ctrl+Backspace byte) carries `mod_ctrl`, and
ESC DEL/BS is Alt+Backspace; the extended protocols report them as
`CSI 127;5u` / `CSI 27;5;127~` and friends, which map through
`key_kind_from_code`. A leading `!` in an empty composer expands to `.cli `
immediately (and pasted/submitted `!cmd` is normalized the same way), so the
input box shows the real chain command before it runs. Both modified forms delete a whole word
(`input::backspace_word`). Because ESC and the byte that follows it can land
in separate `read(2)` calls, the decoder holds a lone trailing ESC back
(`key_decoder::pending_escape`); `terminal_session::flush_pending_input`
emits it as a plain Escape once `kEscapeTimeout` (~20 ms) passes with no
further input, which is what keeps a split ESC DEL decoding as Alt+Backspace
instead of Escape followed by Backspace.

## Testing

- `tests/unit/tui_test_*.cpp` link `dana_tui_lib`. `tui_test_app.cpp` puts a
  fake `prompt` script on `PATH` so `prompt list` and the agent stay hermetic.
- `tests/integration/test_acp.sh` drives the real `prompt --acp-agent` over
  JSON-RPC, including chain mode (`.note` accumulation, `.reply` with no actor,
  context forwarding) and the `.note "..."` script format.

When you change a `session/update` shape, update `acp/protocol.cpp`, the client
parsing in `tui/acp/client.cpp`, `app::on_update`, and both test layers.

## Conventions and gotchas

- Keep `tui/` free of engine headers; everything crosses the ACP boundary.
- `height == 0` means flex, not "empty" — conditionally add zero-height boxes.
- `wrap_lines` strips leading spaces; pre-padded blocks must set `wrap = false`.
- Chat blocks pad to the full width themselves, so the body must not re-wrap.
- The script panel and transcript are separate; `chain_context` is not echoed.
- Both GCC and clang must stay warning-free; `clang-format` the changed files.
- Do not commit unless the user asks.
