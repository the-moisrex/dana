---
name: agents
description: The dana agent system under agents/ — stateful controllers that own the agentic loop. Covers the agent/bridge/toolset/tool_runner/permission/turn_loop architecture, auto-registered .ai.*/.chat.* tool names, the plain/plan/build agents, persistence of the agent per session and turn, path aliasing, and how to add an agent.
---

# Agents — `dana`

Companion skills: `tool-calling` (schemas, executor, policy), `sinks`,
`chain-contract` (view/result/facts), `session` (the durable store),
`tool-development`, `agentic-chains`.

Agents are the **core** of dana's AI design. An agent is not a descriptor the
caller consults; it is the controller that talks to the model, inspects the
answer, finds the tool calls, decides what to run, runs them, folds the results,
and loops. Everything above it only parses the chain, resolves the provider and
session, builds an `agent_context`, and renders the result.

There are two different loops. Do not conflate them:

1. **The transport loop** — the ACP `for(;;)` read/dispatch, the TUI event
   loop, or the CLI chain dispatcher. It receives events: a user turn, cancel,
   a permission answer, an agent switch. It owns *when* an agent runs.
2. **The agentic loop** — send a turn, run the tool calls it contains, feed the
   results back, repeat. The agent owns this loop.

The tool registry stays the **tool** registry. Agents select and use tools;
they never register tools. Adding a tool is still one `DANA_TOOL`.

## Directory layout

```text
agents/
  task.hpp                 # minimal coroutine task<T> + awaitables
  agent.hpp                # agent_info, agent, agent_context, agent_run, registry
  registry.cpp             # DANA_AGENT, lookup, name uniqueness
  context.cpp              # agent_context: facts, fold, permission, session ops
  naming.cpp               # generated .ai.* / .chat.* tool names
  bridge.hpp/.cpp          # bridge ops seam + opened_transport metadata
  context_policy.hpp/.cpp  # API summarizer wiring + bounded chat fresh-chat handoff
  tools/
    toolset.hpp            # value type: names/categories/exclusions
    catalog.cpp            # build text catalog + native tool definitions
    tool_runner.cpp        # extract, run, fold, repeat/read-version guards
    permission.cpp         # permission_gate over policy::engine + callback
  turn_loop.hpp/.cpp       # the reusable mechanical driver (was ai/agent_loop)
  plain.cpp                # default: one turn, no instructions, no tools
  plan.cpp                 # read-only coding agent
  build.cpp                # full coding agent
  chain.cpp                # later: delegates to the chain dispatcher
```

`agents/` is globbed into `dana_lib` by `CMakeLists.txt`. `ai/` keeps providers,
`sink_session`, `cli`, `turn`, and `compaction`; it loses `agent_loop` — the
agentic driver belongs to `agents/`.

## Core types

```cpp
namespace dana::agents {

struct agent_info {
    std::string_view name;
    std::string_view description;
    // No style token: a color/icon is the client's concern. The TUI maps a
    // known name to a palette entry and hashes anything else.
};

struct agent {
  public:
    virtual ~agent() = default;
    [[nodiscard]] virtual agent_info info() const = 0;

    // The agent owns the loop. It may call turn_loop, orchestrate several
    // phases, run sub-agents, or hand off to the chain engine.
    virtual task<agent_result> run(agent_context& ctx) = 0;
};

} // namespace dana::agents
```

There is **no** `visible()` and **no** `authorize()` virtual. Those were the
inversion: they let the caller own the decision and only ask the agent for an
opinion. Instead the agent composes reusable objects (`toolset`, `tool_runner`,
`permission_gate`) and makes the decision itself. Sharing between agents is
done by reusing those objects, not by a base-class hook.

`agent_context` is the single bundle the dispatcher constructs and passes in.
It borrows the chain `view`, the resolved bridge, the durable run, the tool
runner, and the permission gate; it never opens `dana.db` itself.

```cpp
struct agent_context {
  public:
    [[nodiscard]] bridge&          transport();    // chat_bridge | api_bridge
    [[nodiscard]] agent_run&       run();          // durable id/turn/facts/transcript
    [[nodiscard]] tool_runner&     tools();        // catalog, extract, execute, fold
    [[nodiscard]] permission_gate& permission();   // policy::engine + callback
    [[nodiscard]] std::string_view input() const;

    [[nodiscard]] facts const& prior() const;
    void publish(std::string_view key, std::string_view value);
    void unpublish(std::string_view key);

    void append(tool_result const&);
    void replace(tool_result const&);
    void append_text(std::string_view);
    void replace_text(std::string_view);

    [[nodiscard]] task<tool_result> run_tool(tool_call::call);
    [[nodiscard]] task<bool>        ask(tool_call::call);

    // durable session ops
    [[nodiscard]] task<void>        rollback(std::size_t turns);
    [[nodiscard]] task<std::string> fork(std::string_view boundary);
    [[nodiscard]] task<agent_result> run_subagent(std::string_view name, std::string input);
};
```

`append` vs `replace` is the agent's call. `turn_loop` appends each tool result
and replaces the context with the final answer; a custom agent may accumulate a
transcript, keep a side buffer, or discard a result.

## Coroutines

`agents/task.hpp` provides a minimal lazy `task<T>`: movable, awaitable,
`co_await`-composable, driven by the session loop. In v1 the awaitables may
complete inline because dana is synchronous today; the API is already
suspension-ready, so real async/cancellation later does not change agent code.

```cpp
task<agent_result> custom_agent::run(agent_context& ctx) {
    auto read = co_await ctx.run_tool("read", {{"file", "src/main.cpp"}});
    ctx.append(read);

    tool_call::call edit;
    edit.name  = "edit";
    edit.input = {{"path", "src/main.cpp"}, {"line", 42}, {"new", "..."}};
    if (co_await ctx.ask(edit)) {
        ctx.append(co_await ctx.run_tool(edit));
    }

    auto child = co_await ctx.run_subagent("plan", "review this change");
    ctx.append_text(child.answer);

    co_return agent_result{.answer = ..., .context = ctx.transport().context()};
}
```

Lifetime rule: `agent_context&` must outlive the task. The session owns it, so
this is naturally true; do not store a reference to a temporary context in a
coroutine frame.

## Bridges — chat vs API

The bridge is a thin execution seam, not a metadata or policy object.
`opened_transport` owns `ai::sink_session` (through a `unique_ptr`, so the
reference borrowed by the bridge stays stable) and exposes non-virtual metadata
derived from the provider/session: `mode()`, `native_tools()`, `owns_history()`,
`provider_info()`, `conversation()`, `context_tokens()`, `model()`.

```cpp
enum struct bridge_mode { chat, api };

struct bridge_io { std::function<void(std::string_view)> out, err; };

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

std::unique_ptr<opened_transport> make_transport(ai::sink_session session, bridge_io io);
```

- **`chat_bridge`** — browser chat: `append_tool_results` is an explicit no-op
  because the site owns history and tool results travel as text.
- **`api_bridge`** — HTTP API: `append_tool_results` forwards `role: tool`
  messages to the conversation.

Compaction policy lives in `agents/context_policy.{hpp,cpp}`, owned by the
agent loop:

- Native/API sessions build the compaction summarizer from the opened session
  (`make_api_summarizer`) and pass it to `send()` and `loop_options::summarize`.
- Chat sessions do not use an in-place summarizer. When their context budget is
  reached (proactively or via a typed `ai::turn_failure::context_limit`), the
  agent opens a fresh chat (`open_transport(..., fresh_chat=true)`) and sends an
  explicit bounded continuation handoff (`build_chat_handoff`) that repeats the
  setup/catalog, original task, latest answer, recent evidence and next step.
  Fresh-chat restarts are capped and never reset the overall turn budget; a
  failed turn with a partial answer or accepted turn is never auto-resent.
- Provider adapters tag context-limit errors as `turn_failure::context_limit`;
  other failures remain `turn_failure::other`.

## Reusable orchestration

These are *called by* agents and never call back into them:

- **`toolset`** — value type: advertised names + categories + exclusions. Plan
  builds one without `edit`/`write`/`run`; build builds the full one; plain
  builds an empty one.
- **`catalog`** — `build(toolset)` (text catalog), `build_native(toolset)`
  (OpenAI-style definitions), `snapshot(toolset)`. Moved out of
  `tools/ai.cpp`.
- **`tool_runner`** — `extract(turn)`, `run(batch)`, `fold(result, fold_mode)`,
  plus repeat detection, the read-version guard, and the verify/clang-tidy
  hooks. It is the single execution path for native, text, sub-agent, and MCP
  calls.
- **`permission_gate`** — `ask(call)` over `policy::engine` plus the
  terminal/ACP callback. Plan configures a read-only `cli` predicate; the
  global policy remains the second gate.
- **`turn_loop`** — the moved `run_agent_loop` (`ai/agent_loop.{hpp,cpp}` →
  `agents/turn_loop.{hpp,cpp}`), operating on `bridge&` + `tool_runner&` +
  `loop_options`. It is the standard implementation an agent may call; it is
  not a base class and not mandatory.

`plain` does not use `turn_loop`: one `transport().send(input)`, no tools, no
instructions. `plan` and `build` both delegate to the free function
`agents::run_standard(ctx, options)` in `agents/standard.{hpp,cpp}`, which builds
the first message, wires `turn_loop` to the bridge/tool runner/display, handles
the fallback-model reopen, and returns an `agent_result`.

## Prompt names and auto-registration

The static `.ai.<provider>` / `.chat.<provider>` / `.ai.<provider>.loop` /
`.chat.<provider>.loop` registrations are gone. Names are generated once at
startup by `agents/naming.cpp`:

- For every provider `P`:
  - `mode = P->info().api ? "ai" : "chat"`, `token = strip -api suffix`.
  - register `"<mode>.<token>.<agent>"` for every registered agent. The bare
    `"<mode>.<token>"` name stays with the static sink registration (it carries
    the provider help and completion) and resolves to `plain`.
- For every agent `A`: register `"ai.<A>"` and `"chat.<A>"` (provider from
  context / last used).
- Keep the special static names: `.ai.debate`, `.chat.debate`, `.ai.reply`,
  `.chat.reply`.

So `.ai.gap` == `.ai.gap.plain`, `.chat.gap` == `.chat.gap.plain`,
`.ai.gap.build`, `.chat.gap.plan`, and providerless `.ai.plan` all resolve.
A providerless name reuses the last provider of the same kind (`.ai.*` prefers
an API provider, `.chat.*` a web one); an explicit `--provider` overrides that.
`.ai.loop` and `.chat.loop` are **removed**; `.loop` is not an alias.

Resolution in the single dispatcher `execute_agent_prompt(view&, result&)`:

```text
name = v.name                 // e.g. "ai.gap.build"
mode = prefix before first '.' // ai | chat
rest = remainder               // "gap.build" | "gap" | "build"
two parts        -> provider = part0, agent = part1
rest is provider -> provider = rest,  agent = plain
rest is agent    -> provider = context/last, agent = rest
provider resolved with canonical_provider(mode + "." + provider)
```

Registration mechanics:

- `agents::register_agent_prompts()` runs at the top of `app/prompt/main.cpp`,
  **before** `parse_chain`, and appends to the static registry via
  `register_tool`. Names live in a process-lifetime container so the borrowed
  `string_view`s stay valid.
- `get_all_tools()`, `parse_chain`, completion, `prompt list`, and `.tools`
  all see the generated names with no signature changes.
- Raise the tool-registry capacity (250 → 512).
- An agent name may not equal a provider token; `register_tool` aborts on
  duplicates, so collisions fail loudly at startup.

## Persistence

A turn is self-describing even if the session agent later changes.

- `session_record.agent` already exists; set it on the first turn.
- `turn_record.agent` and the `turn.agent` column are in place; the migration
  is idempotent (`ALTER TABLE turn ADD COLUMN agent TEXT NOT NULL DEFAULT ''`,
  `PRAGMA user_version = 2`).
- Set it in `begin_turn`/`finish_turn` from the running agent name.
- Surface it in `.history`, `.last`, and the ACP/TUI status.

## Facts

`ctx.prior()` is the same facts channel the chain uses: read `keys::clang_tidy`,
`keys::focus`, `keys::path_alias`, etc. `ctx.publish()`/`ctx.unpublish()` write
the agent's own keys. Facts are per session and survive a resume through the
store's facts timeline (`state::facts_at`).

## Session control

- **rollback(n)** — remove the last `n` turns from the store, truncate the
  in-memory transcript, and recompute facts with `state::facts_at`.
- **fork(boundary)** — create a new session copying turns/messages up to the
  boundary; `session_record` already has `parent_id`, `fork_session_id`,
  `fork_boundary`, and there is a `branch` table. Needs a new
  `state::fork_session` API (the schema is ready).
- **run_subagent(name, input)** — create a child session (`kind = "child"`,
  `parent_id` set), instantiate the named agent through the registry, run it,
  and record the turn.
- **ask(call)** — wraps `policy::engine::evaluate_tool`; an `ask` becomes the
  permission callback or `--yes`.

## Registry

Agents are per-session stateful objects, so register a factory:

```cpp
using agent_factory = std::unique_ptr<agent> (*)();

bool register_agent(agent_info info, agent_factory factory) noexcept;
std::unique_ptr<agent> create_agent(std::string_view name);
std::vector<agent_info> list_agents();
agent_info const*       find_agent_info(std::string_view name);

#define DANA_AGENT(NAME, DESC, TYPE)                                                 \
    namespace {                                                                      \
        [[maybe_unused]] bool const dana_agent_reg_##__LINE__ =                      \
          ::dana::agents::register_agent({NAME, DESC},                               \
                                         []() -> std::unique_ptr<::dana::agents::agent> { \
                                             return std::make_unique<TYPE>();        \
                                         });                                         \
    }
```

Registration fails loudly on duplicate names. Presentation is not part of the
domain registry: the TUI derives an agent badge color from the name (a fixed
palette for the built-ins, a stable FNV-1a hash otherwise), so two agents may
share a color without aborting startup.

## The shipped agents

- **plain** — the default. One `bridge.send(input)`, no instructions, no tools,
  no loop. This is today's plain `.ai.<provider>` sink, unified into the agent
  model so every turn records an agent. It must preserve the plain-sink flags
  (`--list`, `--print-session`, `--system`, attachments).
- **plan** — `turn_loop`; `toolset` excludes `edit`/`write`/`run`; the
  permission gate allows `cli` only for read-only argv; instructions are the
  plan phases.
- **build** — `turn_loop`; full `toolset`; nudge/refusal behavior; instructions
  are the coding preamble.
- **chain** (later) — overrides `run()` and delegates to the chain dispatcher;
  no AI loop.

## Adding an agent

1. Create `agents/<name>.cpp`.
2. Subclass `agent`; implement `info()` and `run(agent_context&)`.
3. Compose the reusable pieces: build a `toolset`, call `turn_loop` (or drive
   `ctx.transport()` yourself), run tools through `ctx.tools()`, gate through
   `ctx.permission()`.
4. End the file with `DANA_AGENT("name", "description", class_name);`.
5. Pick a name that does not collide with a provider token: `naming.cpp`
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

- `.ai.*` / `.chat.*` tools are generated from the provider × agent
  cross-product; `plain` is the default agent; `.loop` is gone.
- ACP: `session/new { "agent": "plan" }`; `session_record.agent` persists it,
  and each turn records its own agent.
- TUI: agent selector + colored status line from `list_agents()`.

## Build, test, lint

```bash
cmake -S . -B build-debug -DCMAKE_BUILD_TYPE=Debug
cmake --build build-debug -j 8 && ctest --test-dir build-debug
clang-format -i $(git ls-files '*.cpp' '*.hpp')
clang-tidy -p build-debug $(git ls-files 'agents/*.cpp' 'agents/*.hpp')
```

Tests:

- `test_agents` — registry lookup/factory lifetime, `task<T>` composition,
  naming resolution (provider/agent/default), `plain` == old sink behavior,
  plan `toolset`/permission, build full `toolset`.
- `test_bridge` — chat vs api selection, metadata derived from the session,
  `append_tool_results` no-op on chat / forward on api.
- `test_context_policy` — chat handoff framing/bounds, proactive budget check,
  handoff cap.
- `test_agent_loop` — exercises `agents::run_loop` (the moved driver) and the
  truncation helpers.
- `test_state` — turn `agent` round-trip + migration.
- `test_alias` — the path mapping.
- Integration: `.ai.gap.build` / `.ai.gap.plan` / `.ai.gap.plain` / providerless
  `.ai.plan`, and that `.ai.loop` is gone.

## Performance and C++ guidelines

- Generated names are built once at startup; no per-invocation allocation.
- Reuse `tool_runner`/`catalog` buffers per run; compile schemas once.
- `[[nodiscard]]`, designated initializers, `std::span`/`string_view`, `const`
  correctness, `noexcept` where valid; `std::println` over `fprintf`;
  `.at()`/ranges over unchecked `[]`; no reference coroutine parameters (or a
  scoped `NOLINT`); keep the `DANA_AGENT` macro with a targeted `NOLINT`.
- `bridge` virtual dispatch per turn is negligible; avoid `std::function` on the
  per-call path where a small struct works.
