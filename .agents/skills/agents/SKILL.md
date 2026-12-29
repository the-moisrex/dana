---
name: agents
description: The dana agent layer under agents/ — ordinary node functions driving an agent_context. Covers nodes, agent_context, agent_flags, agent_ui, tool_batch, toolset, prompt_builder, permission, auto-registered .ai.*/.chat.* names, path aliasing, and how to add an agent.
---

# Agents — `dana`

Companion skills: `tool-calling` (schemas, executor, policy), `sinks`,
`chain-contract` (`basic_context`/facts), `session` (the durable store),
`tool-development`, `agentic-chains`.

Agents are **ordinary middleware node functions**, not classes or registered
controllers. Every agent implements `dana::node_task node()` (using the ambient
`dana::context` proxy) and owns its own turn/tool loop. There is no `agent` base class, no agent
registry, no `DANA_AGENT` macro, and no `standard_loop`/`standard` engine. The
complete built-in list is a constexpr table in `agents/nodes.cpp`.

Two loops still exist and must not be conflated:

1. **The transport loop** — the ACP `for(;;)` read/dispatch, the TUI event
   loop, or the CLI chain dispatcher. It receives events: a user turn, cancel,
   a permission answer, an agent switch. It owns *when* an agent runs.
2. **The agentic loop** — send a turn, run the tool calls it contains, feed the
   results back, repeat. Each agent node owns this loop directly; there is no
   shared `run_agent_loop` engine.

The tool registry stays the **tool** registry. Agents select and use tools;
they never register tools. Adding a tool is still one `DANA_TOOL`.

## Directory layout

```text
agents/
  nodes.hpp/.cpp          # agent_node_info table, dispatch + invoke
  plain.cpp               # plain_node
  plan.cpp                # plan_node + plan instructions
  build.cpp               # build_node + build instructions
  explore.cpp             # explore_node + explore instructions
  agent_context.hpp/.cpp  # per-invocation state: transport, tools, instructions, fallback, handoff, compaction, save
  agent_flags.hpp/.cpp    # plain CLI flag values + provider resolution
  agent_ui.hpp/.cpp       # display helpers writing through the invocation ctx
  bridge.hpp/.cpp         # bridge ops seam + opened_transport metadata
  context_policy.hpp/.cpp # API summarizer wiring + bounded chat fresh-chat handoff
  permission.hpp/.cpp     # permission_gate, transport_policy, compose_gate
  prompt_builder.hpp/.cpp # toolset catalog, system/user prompt parts, resume message
  toolset.hpp/.cpp        # tool_ref + toolset value type
  tool_batch.hpp/.cpp     # awaitable tool-batch primitive (text + native)
  turn_driver.hpp/.cpp    # provider-independent turn driver + standard_policy
  naming.hpp/.cpp         # generated .ai.* / .chat.* tool names
```

`agents/` is globbed into `dana_lib` by `CMakeLists.txt`. `ai/` keeps providers,
`sink_session`, `cli`, `turn`, and `compaction`; the loop and agent policy live
in `agents/`.

## Core types

```cpp
namespace dana::agents {

struct agent_node_info {
    std::string_view name;
    std::string_view description;
    node_task (*fn)(agent_flags) = nullptr;
};

std::span<agent_node_info const> agent_nodes() noexcept;
agent_node_info const*           find_agent_node(std::string_view name) noexcept;

node_task plain_node(agent_flags flags);
node_task plan_node(agent_flags flags);
node_task build_node(agent_flags flags);
node_task explore_node(agent_flags flags);
node_task dispatch_agent_node();
node_task invoke_agent_node(agent_flags flags);

} // namespace dana::agents
```

- `agent_nodes()` returns the complete built-in table:
  `plain`, `plan`, `build`, `explore`.
- `invoke_agent_node(flags)` looks up the table by `flags.agent` and awaits its
  node; an unknown name throws `usage_error`.
- `dispatch_agent_node()` parses the prompt name/flags once and passes them to
  `invoke_agent_node`. Every generated `.ai.*`/`.chat.*` descriptor and every
  bare provider sink points at this node.
- Each built-in node receives the parsed `agent_flags`, constructs an
  `agent_context`, calls `prepare()`, sets its toolset/grant and instructions,
  optionally answers `--print-prompt`, calls `start()`, and then runs its own
  explicit turn loop over `ctx.ai(...)`, `ctx.run_tools(...)` /
  `ctx.run_native_tools(...)`, `ctx.tool_prompt(...)`, and `ctx.finish(...)`.
  `plain` skips the loop and calls `run_single_turn()`.

`agent_context` owns everything agent-related for one invocation: the opened
provider conversation, toolset/instructions, permission gate, display,
budgets, compaction state, and persistence. It is not an agent controller; the
node owns the loop:

```cpp
struct agent_context {
    explicit agent_context(agent_flags flags);

    bool prepare();              // resolve provider/options/display; false on --list/--print-session
    void set_tools(toolset base_tools, access granted_mask);
    void set_instructions(std::string instructions);
    bool print_prompt(bool single_turn);
    void start();                // open transport, build first prompt + loop options
    void run_single_turn();      // plain path: one turn, no tools

    co_task<ai::turn_result>           ai(std::string_view prompt); // provider turn + fallback + chat handoff
    co_task<std::optional<tool_batch>> run_tools(std::string_view answer);
    co_task<std::optional<tool_batch>> run_native_tools(std::vector<ai::native_call> const& calls);
    std::string                        tool_prompt(std::string_view blocks) const; // truncate + compact
    std::string                        compact_transcript(std::string_view transcript) const;
    no_tool_call_decision              no_tool_call(no_tool_call_context const& info) const;
    void after_turn();           // persist after a successful turn
    void save();
    void set_final_step(bool final);
    static std::string pending_background();
    void finish(loop_result const& result); // publish output/facts, translate failures
    loop_options const& loop() const noexcept;
    bool tools_failed() const noexcept;
    bool tools_cancelled() const noexcept;

    basic_context const& agent_view() const noexcept;
    alias::table const&  aliases() const noexcept;
    agent_flags const&   flags() const noexcept;
    toolset const&       tools() const noexcept;
    agent_ui&            ui() noexcept;
    bridge&              operations() const noexcept;
    // plus provider/native/chat/snapshot/session_context accessors
};
```

`agent_flags` is a plain value struct parsed from the invocation's arguments
(`parse_agent_flags()`): `--provider`,
`--max-turns`, `--max-calls`, `--tool-head`, `--tool-bytes`, `--context-tokens`,
`--reserve-tokens`, `--tool-preview`, `--verify`, `--tools`, `--fallback-model`,
`--mcp`/`--mcp-server`, `--read-only`, `--real-paths`, `--show-tools`,
`--no-tools`, `--transcript`, `--yes`, `--print-prompt`, `--any`/`--global`,
plus forwarded provider options. It carries no loop objects, callbacks or
session state. `last_ai_provider(global)` reads the terminal/global
last-provider marker.

## Coroutines

The runtime task type is `dana::co_task<T>` (`runtime/co_task.hpp`), with
`using node_task = co_task<void>;`. `co_task` is lazy, move-only, supports
`co_await`, typed `co_yield` output events, and `sync_wait` drives a top-level
task when a synchronous caller (ACP, tests, callbacks) needs a result. Node
functions are resumed by the dispatcher/`invoke_tool`; they can `co_await
context.next()` to advance to the next invocation in the chain.

```cpp
node_task custom_node() {
    // do work, emit/write through the ambient context
    co_yield context.out(); // or context.emit(out_event{...})
    co_await context.next();
}
```

Lifetime rule: the active `basic_context` is dynamically scoped at each
synchronous resume boundary (`runtime/dynamic_scope.hpp`); do not store a
`dynamic_scope` across a real coroutine suspension. The dispatcher owns the
context for the duration of the invocation.

## Bridges — chat vs API

The bridge is a thin execution seam, not a metadata or policy object.
`opened_transport` owns `ai::sink_session` (through a `unique_ptr`, so the
reference borrowed by the bridge stays stable) and exposes non-virtual metadata
derived from the provider/session: `mode()`, `native_tools()`, `owns_history()`,
`provider_info()`, `conversation()`, `context_tokens()`, `model()`.

```cpp
enum struct bridge_mode { chat, api };

struct bridge_io {
    std::function<void(std::string_view)>        out, err;
    std::function<void(ai::stream_event const&)> on_event;
};

struct bridge {
    virtual ~bridge() = default;
    [[nodiscard]] virtual ai::turn_result
    send(std::string_view prompt, std::function<std::string(std::string_view)> summarize) = 0;
    virtual void append_tool_results(std::vector<ai::tool_result_message> const&) = 0;
    [[nodiscard]] virtual bool is_answered(std::string_view call_id) const = 0;
    virtual void save() = 0;
};

struct opened_transport {
    std::unique_ptr<ai::sink_session> session;
    std::unique_ptr<bridge>           ops;
    // non-virtual metadata helpers over session/provider_info
};

std::unique_ptr<opened_transport> make_transport(ai::sink_session session, bridge_io wiring);
std::unique_ptr<bridge>           make_bridge(ai::sink_session& session, bridge_io wiring);
```

- **`chat_bridge`** — browser chat: `append_tool_results` is an explicit no-op
  because the site owns history and tool results travel as text.
- **`api_bridge`** — HTTP API: `append_tool_results` forwards `role: tool`
  messages to the conversation.

Compaction policy lives in `agents/context_policy.{hpp,cpp}`, owned by the
session/agent loop:

- Native/API sessions build the compaction summarizer from the opened session
  (`make_api_summarizer`) and pass it to `send()` and `loop_options::summarize`.
- Chat sessions do not use an in-place summarizer. When their context budget is
  reached (proactively or via a typed `ai::turn_failure::context_limit`), the
  session opens a fresh chat (`open_transport(..., fresh_chat=true)`) and sends
  an explicit bounded continuation handoff (`build_chat_handoff`) that repeats
  the setup/catalog, original task, latest answer, recent evidence and next
  step. Fresh-chat restarts are capped and never reset the overall turn budget;
  a failed turn with a partial answer or accepted turn is never auto-resent.
- Provider adapters tag context-limit errors as `turn_failure::context_limit`;
  other failures remain `turn_failure::other`.

## Reusable orchestration

These are called by agent nodes and never call back into them:

- **`toolset`** — value type: `tool_ref` handles, optional whitelist
  (`include`/`set_only`), exclusions, and an `access` mask (`set_access`).
  `visible(tool)` checks capability coverage, whitelist and exclusions;
  `can_edit()` reports whether any visible tool has `edits_files`.
  `find_tool(name)` resolves a registered descriptor into a `tool_ref`.
- **`prompt_builder`** — `effective_toolset`, `build_chat_catalog`,
  `build_native_tools`, `catalog_fingerprint`, `build_agent_system`,
  `build_agent_user`, `build_agent_message`, `build_prompt` and
  `build_resume_message`. Tool usage guidance comes from each visible tool's
  `guidance_fn`; the builder never hard-codes tool-specific text.
- **`tool_batch_state`** — awaitable `run_text(answer)` and
  `run_native(calls, transport)` over the shared `tool_exec` executor. It owns
  repeat detection, the read-version guard, per-call/batch hooks, verify and
  clang-tidy hooks, and display through `agent_ui`.
- **`permission_gate` / `transport_policy` / `resolved_permission`** —
  `build_user_policy` layers saved grants, user/project permission files and
  agent rules over `permission::default_agent_policy`; `compose_gate` joins the
  agent's gate with the transport callbacks (`tty_ask`, ACP request,
  `on_always`, `question::tty_ask`).
- **`turn_driver`** — kept as a provider-independent helper used by ACP and
  tests: `run_turn_driver(initial, loop_options, loop_io, turn_policy)` returns
  `co_task<loop_result>` and injects all side effects through `loop_io`
  callbacks. The built-in agent nodes do not use it; they run their own loop.
  `standard_policy(nudge_on_no_action, refusal_retries)` supplies refusal
  retries, no-action nudging and the DONE completion marker (used by
  `agent_context`). `truncate_tool_result`/`truncate_tool_blocks` apply the
  per-result budget.
- **`agent_ui`** — writes status/usage/prose/tool results through the
  invocation context's typed output pipeline (`context.emit`, `context.write_stdout`,
  `context.write_stderr`) so streaming, filters and `--head` apply uniformly.

`plain` skips the loop: `run_single_turn()` sends one turn with no tools and no
instructions. `plan`, `build` and `explore` each construct an `agent_context`,
set their tools/grant/instructions, start it, and run the same explicit loop:
check the turn budget, call `ctx.ai(...)`, run any tool calls, feed results back
via `ctx.tool_prompt(...)`, and finish with `ctx.finish(result)`.

## Prompt names and auto-registration

Static `.ai.<provider>` / `.chat.<provider>` / `.loop` registrations are gone
except for the bare provider sinks and the special `.ai.debate`/`.chat.debate`/
`.ai.reply`/`.chat.reply` names. Names are generated once at startup by
`agents/naming.cpp`:

- For every provider `P`:
  - `mode = P->info().api ? "ai" : "chat"`, `token = strip -api suffix`.
  - register `"<mode>.<token>.<agent>"` for every node in `agent_nodes()`. The
    bare `"<mode>.<token>"` name stays with the static sink registration (it
    carries the provider help and completion) and dispatches to the selected
    agent (`build` for `.ai.*`, `plain` for `.chat.*` by default).
- For every agent `A`: register `"ai.<A>"` and `"chat.<A>"` (provider from
  context / last used).
- Keep the special static names: `.ai.debate`, `.chat.debate`, `.ai.reply`,
  `.chat.reply`.

So `.ai.gap` resolves to `.ai.gap.build` and `.chat.gap` to `.chat.gap.plain`;
`.ai.gap.build`, `.chat.gap.plan`, and providerless `.ai.plan` all resolve.
A providerless name reuses the `keys::ai_provider` fact or the last provider of
the same kind (`.ai.*` prefers an API provider, `.chat.*` a web one); an
explicit `--provider` overrides that. `.ai.loop` and `.chat.loop` are
**removed**; `.loop` is not an alias.

`parse_agent_prompt(name)` splits a generated name:

```text
name = context.name()          // e.g. "ai.gap.build"
mode = prefix before first '.' // ai | chat
rest = remainder               // "gap.build" | "gap" | "build"
two parts        -> provider = part0, agent = part1
rest is provider -> provider = rest,  agent = "" (resolved by flags/session)
rest is agent    -> provider = "",    agent = rest (providerless)
```

`agent_flags` resolves an omitted agent to `plain` for `.chat.*` and `build`
for `.ai.*`. The agent is selected only by the prompt name; `--agent` was
removed and is rejected with a `usage_error`.

Registration mechanics:

- `agents::register_agent_prompts()` runs at the top of `app/prompt/main.cpp`
  and in ACP startup, **before** `parse_chain`, and appends to the static
  registry via `register_tool`. Names live in a process-lifetime container so
  the borrowed `string_view`s stay valid.
- `get_all_tools()`, `parse_chain`, completion, `prompt list`, and `.tools`
  all see the generated names with no signature changes.
- An agent name may not equal a provider token; `validate_agent_names` aborts
  loudly at startup on a collision.

## Persistence

A turn is self-describing even if the session agent later changes.

- `session_record.agent` exists; set it on the first turn.
- `turn_record.agent` and the `turn.agent` column exist.
- Set it in `begin_turn`/`finish_turn` from the running agent name.
- Surface it in `.history`, `.last`, and the ACP/TUI status.
- `agent_context::prepare()` reports an agent change through
  `chain_scope::emit_progress(agent_selected_event{...})` (once per changed
  agent in the process) only after `--list`/`--print-session` early returns and
  successful setup.

## Facts

`context.prior()` is the same facts channel the chain uses: read
`fact_keys::ai_provider`, `fact_keys::focus`, `fact_keys::path_alias`, etc.
`context.published().set(...)` writes the agent's own keys: `ai_provider`, `agent`,
`path_alias` (when non-empty) and `ai_answer` (when non-empty). Facts are per
session and survive a resume through the store's facts timeline
(`state::facts_at`).

## Subagents and session control

- **`subagent`** (`tools/subagent.cpp`) is a tool, not an agent method. It
  resolves the target with `find_agent_node`, builds a call-local
  `basic_context` (`name = "ai." + agent`, parent facts/env/grant/api mode, the
  task as chain text, an exhausted cursor), and invokes the same descriptor
  through `invoke_tool`. Nesting is capped at depth 3 (`thread_local
  g_subagent_depth`); the tool hides itself at the cap and reports unknown
  agents through `tool_result`. It carries the parent's `ai_provider` fact and
  an optional `model` override as `--provider`/`--model` args.
- There are no agent-layer `rollback`/`fork` methods. Session rollback/forking
  lives in the durable session store (`session` skill) and ACP/TUI session
  management.
- **`ask`** is the permission callback in `transport_policy`, routed through
  `policy::engine` and the TTY/ACP approval flow.

## The shipped agents

- **plain** — the default. `run_single_turn()`: one provider turn, no
  instructions, no tools. Preserves the plain-sink flags (`--list`,
  `--print-session`, `--system`, attachments).
- **plan** — explicit node loop; read-only access
  (`read_only_access(access::question | access::todo)`), plan-phase
  instructions.
- **build** — explicit node loop; full toolset, native/text coding
  instructions, nudge/refusal behavior.
- **explore** — explicit node loop; read-only access, exploration-specialist
  instructions.

## Adding an agent

1. Add a new `agents/<name>.cpp` with `node_task <name>_node(agent_flags flags)`
   and declare it in `agents/nodes.hpp`.
2. Construct an `agent_context`, call `prepare()`, call `set_tools(...)` and
   `set_instructions(...)`, handle `print_prompt(...)`, call `start()`, then
   run the turn loop with `co_await ctx.ai(...)`, `ctx.run_tools(...)` /
   `ctx.run_native_tools(...)`, `ctx.tool_prompt(...)`, and `ctx.finish(...)`
   (or `run_single_turn()` for a single-turn agent).
3. Add one entry to the `agent_nodes()` table in `agents/nodes.cpp`; the
   dispatcher and generated descriptors pick it up automatically.
4. Pick a name that does not collide with a provider token: `naming.cpp`
   aborts at startup if it does. Add a naming test if it is close.

## Path aliasing (`runtime/alias.*`, `.paths.hide`, `.paths.reveal`)

The AI-facing path layer: real absolute paths are replaced with a stable,
non-existent placeholder directory and translated back when the model names a
file. `runtime/alias.{hpp,cpp}` is the reusable mechanism; the agent's first
message builds a table for its workspace, and `.paths.hide` publishes one for
every later `.ai.*` sink.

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

## Transport behavior the agent inherits

- **The first message** carries the agent instructions, the working directory
  and git root, the catalog for the agent's `toolset`, the project's `AGENTS.md`
  (opt-in with `--agents`) and the chain context under `# Task`. The chat
  catalog is sent **once per chat session**; a resumed session gets only the task
  plus a compact `## Tools (updated)` block when the catalog fingerprint
  changed, and a fresh-chat handoff repeats the setup/catalog because the new
  chat has not seen it. The native transport advertises tools structurally and
  never re-sends the prose catalog. Later turns carry only the tool results.
- **Approval.** Read-only tools (`read`, `grep`, `glob`, `files`) run freely.
  `edit` and `write` are allowed when their target path resolves inside the git
  root and ask outside it. `cli` is checked as the command it will run (a plain
  `cli` argv is unwrapped; a compound shell command falls back to asking for
  `cli` itself), so the built-in read-only allowlist applies to `git status`,
  `rg`, `find`, and so on. `run` asks. `--yes` turns asks into allows but never
  overrides a deny. A deny or a cancelled ask always aborts, whatever
  `--on-error` says. The agent's capability grant (`context.granted() &
  granted_mask`, minus write/executable under `--read-only`) is the hard
  boundary; plan/explore start from `read_only_access()`.
- **Budgets.** `--max-turns N` (25 for chat, unlimited for native/API),
  `--max-calls N` per turn (64, excess calls are dropped with a note),
  `--tool-head N` (400) and `--tool-bytes N` (64 KiB) truncate each result so
  one big read cannot poison the context. Reaching `--max-turns` while the model
  is still calling tools is not an error: it is reported on stderr and the last
  answer is kept. `--context-tokens N` sets the model context window used by
  compaction (`0` disables it) and `--reserve-tokens N` (4096) is the completion
  budget kept free; the transcript is compacted before every send
  (`ai/compaction.*`), whole tool-call/result units at a time, never orphaning a
  result.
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
  (`clang-tidy\nnolint`) and `keys::clang_tidy_baseline`; the legacy
  `keys::clang_tidy` marker is still honoured. The catalog's `tool_extra` /
  `tool_exclude` facts (and each tool's `tool_available_fn`) add the two
  clang-tidy-only tools to the catalog and, after any `edit`/`write`/`nolint`
  batch, re-runs `clang-tidy` read-only on the edited C/C++ files. Only the
  difference against the baseline is fed back, and the baseline is updated in
  place. `--verify CMD` independently re-runs `CMD` (via the `cli` tool) after
  an edit and feeds back its output.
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

## Integration

- `.ai.*` / `.chat.*` tools are generated from the provider × node table
  cross-product; `plain` is the default agent; `.loop` is gone.
- ACP: `session/new { "agent": "plan" }`; `session_record.agent` persists it,
  and each turn records its own agent. `acp/agent.cpp` advertises
  `agents::agent_nodes()` in `initialize` and drives `agents::run_turn_driver`
  directly for its session turns.
- TUI: agent selector + colored status line from the advertised agent list.

## Build, test, lint

```bash
cmake -S . -B build-debug -DCMAKE_BUILD_TYPE=Debug
cmake --build build-debug -j 8 && ctest --test-dir build-debug
clang-format -i $(git ls-files '*.cpp' '*.hpp')
clang-tidy -p build-debug $(git ls-files 'agents/*.cpp' 'agents/*.hpp')
```

Tests:

- `test_agents` — node table lookup, naming resolution
  (provider/agent/default), plan/explore access and toolset visibility,
  permission gate defaults.
- `test_agent_nodes` — custom two-phase node, `subagent` call-local context
  with a fake provider, `--print-prompt` for plain/plan, and an agent node at
  the end of a chain.
- `test_agent_parity` — prompt-builder parity and explicit-argument builders.
- `test_bridge` — chat vs api selection, metadata derived from the session,
  `append_tool_results` no-op on chat / forward on api.
- `test_context_policy` — chat handoff framing/bounds, proactive budget check,
  handoff cap.
- `test_agent_loop` — exercises `run_turn_driver` and the truncation helpers.
- `test_state` — turn `agent` round-trip + migration.
- `test_alias` — the path mapping.
- Integration: `.ai.gap.build` / `.ai.gap.plan` / `.ai.gap.plain` / providerless
  `.ai.plan`, and that `.ai.loop` is gone.

## Performance and C++ guidelines

- Generated names are built once at startup; no per-invocation allocation.
- Reuse `tool_batch_state`/catalog buffers per run; compile schemas once.
- `[[nodiscard]]`, designated initializers, `std::span`/`string_view`, `const`
  correctness, `noexcept` where valid; `std::println` over `fprintf`;
  `.at()`/ranges over unchecked `[]`; no reference coroutine parameters (or a
  scoped `NOLINT`).
- `bridge` virtual dispatch per turn is negligible; avoid `std::function` on the
  per-call path where a small struct works.
