---
name: agent-system
description: The dana agent layer under agents/ — stateful controllers that own the agentic loop, run tools, fold results, read/publish facts, call permissions, roll back or fork sessions, and run sub-agents. Covers the agent registry, DANA_AGENT, the coroutine task type, and how to add plan/build/chain agents.
---

# Agent System — `dana`

Companion skills: `agent-loop` (the existing `.ai.loop` driver and path
aliasing), `tool-calling` (schemas, executor, policy), `sinks`,
`chain-contract` (view/result/facts), `session` (the durable store),
`prompt-development`.

There are two different loops in dana. Do not conflate them:

1. **The transport loop** — the ACP `for(;;)` read/dispatch, the TUI event
   loop, or the CLI chain dispatcher. It receives events: a user turn, cancel,
   a permission answer, an agent switch.
2. **The agentic loop** — send a turn, run the tool calls it contains, feed the
   results back, repeat. `ai::run_agent_loop` is the reusable mechanical driver.

An **agent** is the stateful controller that owns the second loop. It decides
the instructions, which tools are visible, which calls are authorized, how a
result folds into context, the transport (native vs text), budgets, and when to
stop. It may also orchestrate several phases, run sub-agents, roll back turns,
or fork the session. The transport loop creates a session, instantiates an
agent, and calls `run`.

The prompt registry stays the **tool** registry. Agents select and authorize
tools; they never register tools. Adding a tool is still one `DANA_PROMPT`.

## Directory layout

```text
agents/
  task.hpp          # minimal coroutine task<T> + awaitables
  agent.hpp         # agent, agent_info, agent_context, loop_agent
  registry.cpp      # DANA_AGENT, lookup, name/color uniqueness
  context.cpp       # agent_context: tools, fold, permission, session ops
  tools.cpp         # catalog view + visible_tool_names
  loop.cpp          # loop_agent base: the shared standard turn loop
  plan.cpp
  build.cpp
```

`permission.cpp`, `session.cpp`, `subagent.cpp`, and `chain.cpp` are the next
slices: permission and the session helpers currently live in `context.cpp`
(the durable-session paths throw until `core/state` grows fork/rollback).

`agents/` is globbed into `dana_lib` by `CMakeLists.txt`. The low-level
mechanical loop stays in `ai/agent_loop.{hpp,cpp}`; `agents/loop.cpp` adapts it.

## Core types

```cpp
namespace dana::agents {

struct agent_info {
    std::string_view name;
    std::string_view description;
    std::string_view color;   // "#rrggbb", unique across the registry
};

class agent {
  public:
    virtual ~agent() = default;
    virtual agent_info info() const = 0;

    // The agent owns the loop. It may call run_agent_loop, orchestrate several
    // phases, run sub-agents, or hand off to the chain engine.
    virtual task<agent_result> run(agent_context& ctx, std::string_view input) = 0;

    // Hooks a `loop_agent` overrides: the instructions block, catalog
    // visibility, the execution boundary, and loop defaults.
    [[nodiscard]] virtual std::string instructions(agent_context const&) const { return {}; }
    [[nodiscard]] virtual bool visible(std::string_view) const { return true; }
    [[nodiscard]] virtual bool authorize(tool_call::call const&) const { return true; }
    virtual void configure(ai::agent_loop_options&) const {}
};

} // namespace dana::agents
```

`agent_context` is the operations view a controller receives. It borrows the
chain `view`, aliases, catalog snapshot, the shared `policy::engine`, and the
`ai::sink_session` the caller wired in; it never opens `dana.db` itself.

### `agent_context` capability surface

| Capability | API |
| --- | --- |
| Identity | `ctx.info()`, `ctx.chain()` |
| Facts | `ctx.prior()`, `ctx.publish(key, value)`, `ctx.unpublish(key)` |
| Tools | `ctx.tools()`, `ctx.visible(name)`, `ctx.run_tool_now(call)`, `co_await ctx.run_tool(call)` |
| Result fold | `ctx.append(result)`, `ctx.replace(result)`, `ctx.append_text(...)`, `ctx.replace_text(...)` |
| Permission | `ctx.ask_now(call)`, `co_await ctx.ask(call)` |
| Session | `ctx.rollback_now(n)`, `co_await ctx.rollback(n)`, `ctx.fork_now(boundary)`, `co_await ctx.fork(boundary)` |
| Sub-agents | `ctx.run_subagent_now(name, input)`, `co_await ctx.run_subagent(name, input)` |
| Transport | `ctx.native()`, `ctx.session()`, `ctx.aliases()`, `ctx.context()` |

`append` vs `replace` is the agent's call. The standard `loop_agent` appends
each tool result and replaces the context with the final answer; a custom agent
may accumulate a transcript, keep a side buffer, or discard a result.

## Coroutines

`agents/task.hpp` provides a minimal lazy `task<T>`: movable, awaitable,
`co_await`-composable, driven by the session loop. In v1 the awaitables may
complete inline because dana is synchronous today; the API is already
suspension-ready, so real async/cancellation later does not change agent code.

```cpp
task<agent_result> custom_agent::run(agent_context& ctx, std::string_view input) {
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

    co_return agent_result{.answer = ..., .context = ctx.context()};
}
```

Lifetime rule: `agent_context&` must outlive the task. The session owns it, so
this is naturally true; do not store a reference to a temporary context in a
coroutine frame.

## Tools: visibility is not authorization

- `visible(name)` shapes the advertised catalog (token economy).
- `authorize(call)` is the execution boundary and sees the actual call, so a
  plan agent can allow `cli` only for read-only argv.
- The global `policy::engine` remains the second gate. A catalog omission never
  authorizes anything; an agent `authorize` returning false is a hard deny.

`run_tool` goes through `tool_exec::execute` with `run_options` carrying the
agent's authorizer, so every origin (native, text, sub-agent, MCP) shares the
same path.

Sub-agents are exposed to controllers through `agent_context`, not to tools.
A tool that needs to spawn one is a future extension: it would use a scoped
`agents::current()` pointer set by the executor while the tool runs, avoiding a
change to the `execute_fn(view, result)` signature.

## Facts

`ctx.prior()` is the same facts channel the chain uses: read `keys::clang_tidy`,
`keys::focus`, `keys::path_alias`, etc. `ctx.publish()`/`ctx.unpublish()` write
the agent's own keys. Facts are per session and survive a resume through the
store's facts timeline (`state::facts_at`).

## Session control

The API is in place; the durable implementations are the next slice. Until a
session id is wired in, `rollback_now`, `fork_now`, and `run_subagent_now` throw
a `soft_error` naming the missing piece instead of guessing.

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
  permission callback (`ctx.set_permission_callback`) or `--yes`.

## Registry

Agents are per-session stateful objects, so register a factory:

```cpp
using agent_factory = std::unique_ptr<agent> (*)();

bool register_agent(agent_info info, agent_factory factory) noexcept;
std::unique_ptr<agent> create_agent(std::string_view name);
std::vector<agent_info> list_agents();
agent_info const*       find_agent_info(std::string_view name);

#define DANA_AGENT(NAME, DESC, COLOR, TYPE)                                          \
    namespace {                                                                      \
        [[maybe_unused]] bool const dana_agent_reg_##__LINE__ =                      \
          ::dana::agents::register_agent({NAME, DESC, COLOR},                        \
                                         []() -> std::unique_ptr<::dana::agents::agent> { \
                                             return std::make_unique<TYPE>();        \
                                         });                                         \
    }
```

Registration fails loudly on duplicate names **and duplicate colors**. The TUI
converts the hex color through its theme; the agent list is the single source
for name/description/color.

## Adding an agent

1. Create `agents/<name>.cpp`.
2. Subclass `loop_agent` (standard turn loop) or `agent` (custom loop).
3. Override `info()` and `run()`; for `loop_agent`, override `instructions()`,
   `visible()`, `authorize()`, and `configure()` as needed.
4. End the file with `DANA_AGENT("name", "description", "#rrggbb", class_name);`.
5. If the agent restricts tools, `visible()`/`authorize()` are the only place
   to express it; `.ai.loop` derives the advertised catalog from
   `visible_tool_names()` and passes `authorize` into `tool_exec`.

Plan/build are thin subclasses:

- **plan** — `loop_agent`; `visible()` excludes `edit`/`write`/`run`;
  `authorize()` inspects `cli` argv and allows only read-only commands;
  instructions are the plan phases.
- **build** — `loop_agent`; all tools; `configure()` sets nudge/refusal
  behavior; instructions are the coding preamble.
- **chain** — overrides `run()` and delegates to the existing chain dispatcher;
  no AI loop.

## Integration

- `.ai.loop --agent NAME` (default `build`); `--print-prompt` renders the
  selected agent's full prompt, and the advertised tool catalog follows
  `visible()`.
- ACP (next): `session/new { "agent": "plan" }`; `session_record.agent` already
  exists, so persistence/resume is nearly free.
- TUI (next): agent selector + colored status line from `list_agents()`.

## Build, test, lint

```bash
cmake -S . -B build-debug -DCMAKE_BUILD_TYPE=Debug
cmake --build build-debug -j 8 && ctest --test-dir build-debug
clang-format -i $(git ls-files '*.cpp' '*.hpp')
clang-tidy -p build-debug $(git ls-files 'agents/*.cpp' 'agents/*.hpp')
```

Tests: `tests/unit/test_agents.cpp` covers registry lookup and factory
lifetime, `task<T>` value/void composition, plan visibility/authorization
(read-only `cli`, `sed -i`), and build parity. `--print-prompt --agent plan`
is the manual smoke test.
