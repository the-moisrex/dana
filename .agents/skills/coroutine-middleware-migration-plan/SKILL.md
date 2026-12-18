---
name: coroutine-middleware-migration-plan
description: Audit-only migration plan for moving dana's synchronous tool/chain/agent execution to a coroutine middleware design (`node_task node(context& ctx)`, where `using node_task = co_task<void>`), with `view`/`result`/`Next` merged into `context`. Use for reviewing sequencing, risks, tests, target tool examples, and the first vertical slice before implementation.
---

# Coroutine Middleware Migration Plan — Audit Only

**Status:** planning document only. No production code has been changed.
**Scope:** repository-wide audit of `dana` as of the current tree; evidence is cited as
`path:line-line`. Statements marked **Confirmed** are directly visible in the cited
code. Statements marked **Hypothesis / Open** are design inferences that must be
validated by the spikes/tests below.

---

## 1. Executive summary

**Confirmed facts**

- The build is C++26 and produces one shared engine library (`dana_lib`) plus four
  executables (`prompt`, `dana-tui`, `md.extract`, `ai.cli`). Tests are enabled only
  for `Debug` builds (`CMakeLists.txt:8-10`, `CMakeLists.txt:97-102`,
  `CMakeLists.txt:224-249`).
- Every tool registers a `tool_descriptor` whose execution entry is a synchronous
  function pointer, `void (*)(view const&, result&)`. Sinks use the same signature
  and differ only by `chain_role::sink` (`runtime/tool_registry.hpp:72-78`,
  `runtime/tool_registry.hpp:134-148`, `runtime/tool_registry.hpp:256-273`).
- The dispatcher in `app/prompt/main.cpp` owns chain parsing, sink-flag parsing,
  batch partitioning, parallel `fork()` execution, sink barriers, output emission,
  facts merging, history recording, and post-chain finalizers
  (`app/prompt/main.cpp:865-911`, `app/prompt/main.cpp:984-1113`,
  `app/prompt/main.cpp:1132-1600`).
- A chain is a flat list of invocations split into maximal normal/sink runs; it is
  not a dependency graph (`runtime/chaining.hpp:13-47`,
  `runtime/chaining.cpp:165-192`).
- Parallel normal batches are currently separate forked child processes, each
  running one segment and returning an encoded `segment_outcome` over a pipe
  (`app/prompt/main.cpp:479-540`, `runtime/wire.hpp:14-30`).
- The only existing coroutine type is the minimal lazy `agents::task<T>` used by
  agent controllers. It has no scheduler; awaitables complete inline or resume via
  `final_suspend`, and `sync_wait` drives a task synchronously
  (`agents/task.hpp:1-10`, `agents/task.hpp:30-57`,
  `agents/task.hpp:134-153`, `agents/task.hpp:205-217`).
- Agent execution is otherwise synchronous callback-driven: `agent::run` returns a
  `task<agent_result>`, but `run_agent_loop` drives synchronous bridge calls and
  callbacks, and `tools/ai.cpp` calls `sync_wait(agent->run(request))`
  (`agents/agent.hpp:112-126`, `agents/loop.cpp:341-471`,
  `tools/ai.cpp:1195-1198`).
- Nested work is process-based in several places: `.each` forks and `execv`s child
  `prompt` processes, `.exec` runs `process::command`, and `subagent` runs a child
  agent synchronously in-process via `run_sub_tool_text`
  (`tools/each.cpp:435-495`, `tools/each.cpp:791-799`,
  `tools/exec.cpp:190-231`, `tools/subagent.cpp:77-135`).

**Recommendation**

Use a **staged strangler migration**, not a big-bang rewrite:

1. Freeze current behavior with characterization tests and an inventory of all
   descriptors/hooks/roles.
2. Introduce a small runtime coroutine/task seam and a single per-invocation
   `context` that merges the old `view` (read side), `result` (write side), and
   the single-use chain continuation (`Next`). Keep the legacy
   `view`/`result`/`exec_fn` contract alive behind an adapter during transition.
3. Prove the design with one normal tool and one silent sink end-to-end.
4. Migrate the shared execution paths (`run_prompt`, `run_sub_tool_text`,
   `execute_tool`, `run_tool_calls`) before touching agent loops or sink barriers.
5. Keep the dispatcher's sink barrier, fork-based parallel batches, and child
   process behavior until parity tests and explicit scheduling/cancellation designs
   justify changing them.

**Do not** add a general workflow/graph engine now. The current evidence shows a
linear chain with barrier runs and process-level fan-out; a graph layer would add
state and scheduling complexity without a demonstrated non-linear dependency
(`runtime/chaining.cpp:165-192`, `app/prompt/main.cpp:1132-1188`,
`app/prompt/main.cpp:1534-1581`).

**Main risks**

- Coroutine lifetime/reference hazards around borrowed `context` data (the merged
  read/write fields must not outlive the invocation frame).
- Continuation reuse/ownership ambiguity; `co_await ctx.next()` must not be
  assumed reusable and must transfer control at most once.
- Blocking I/O remains blocking under cooperative coroutines; coroutines alone do
  not create asynchrony or zero-cost execution.
- `fork()` after threads/coroutine schedulers is unsafe; current parallel execution
  deliberately forks before reading and expects a single-threaded parent
  (`app/prompt/main.cpp:491-493`).
- Preserving sink failure policies, streaming order, facts merge rules, partial
  error output, stdin spend-once behavior, and finalizer timing.

---

## 2. Repository map

| Area | Files / symbols | Current responsibility | Migration relevance |
| --- | --- | --- | --- |
| Build | `CMakeLists.txt:8-10`, `CMakeLists.txt:39-58`, `CMakeLists.txt:97-182`, `CMakeLists.txt:224-249` | C++26, shared `dana_lib`, self-registering tool/extractor/compressor/agent/ACP/MCP sources, four executables, Debug tests. | New runtime files must be added to `dana_lib`; keep static registration and executable boundaries intact. |
| CLI / dispatcher | `app/prompt/main.cpp:547-560`, `app/prompt/main.cpp:865-911`, `app/prompt/main.cpp:984-1113`, `app/prompt/main.cpp:1132-1600` | Early modes (`--lsp-broker`, `--mcp-server`), chain parse, sink flags, declarations, preflight, no-sink/sink execution, output, history, finalizers. | Primary orchestration code; migration must replace internals without changing observable ordering/policies. |
| Chain parsing/planning | `runtime/chaining.hpp:13-47`, `runtime/chaining.cpp:14-163`, `runtime/chaining.cpp:165-192` | Flat `prompt_invocation` list; `.each` bodies and `.exec --` escape; partition into maximal normal/sink `chain_run`s. | Confirms no graph model exists today; keep this plan model unless a concrete DAG need appears. |
| Stage contract | `runtime/stage.hpp:20-155`, `runtime/stage.hpp:161-181`, `runtime/stage.hpp:237-260`, `runtime/stage.cpp:10-33`, `runtime/stage.cpp:57-124` | `environment`, `stream_config`, spend-once `stdin_source`, read-only `view`, mutable `result`, `declaration`, `finalize_view`, in-process `run_sub_tool*`. | Target design merges `view` + `result` into one per-invocation `context`; still do not collapse unrelated state (facts/chain/history/policy/session) into it. |
| Tool registry | `runtime/tool_registry.hpp:72-78`, `runtime/tool_registry.hpp:125-222`, `runtime/tool_registry.hpp:256-273` | `tool_descriptor`, synchronous `exec_fn`, hooks (`preflight`, `declare`, `finalize`, guards, after-call/batch), role/flags, capability/remote fields, `DANA_TOOL`. | Adapter seam lives here; existing descriptor fields are the compatibility contract. |
| Single-call executor | `runtime/tool_exec.hpp:104-154`, `runtime/tool_exec.cpp:193-409`, `runtime/tool_exec.cpp:415-523` | Resolve/snapshot/availability/capability/authorize/policy/remote/argv/background/sub-tool/schema/truncate pipeline; sequential batch runner with policy engine reuse. | Good candidate for composable middleware after the adapter exists; preserve exact step order and error statuses. |
| Chain state/facts | `runtime/chain_state.hpp:15-24`, `runtime/facts.hpp:158-205`, `app/prompt/main.cpp:1007-1060` | Accumulated text/facts/redaction/incomplete flag; declarations first-writer wins, artifacts last-writer wins. | State ownership and merge timing must remain deterministic; parallel batches currently merge in argv order. |
| Sink layer | `runtime/sink.hpp:16-44`, `runtime/sink.cpp:43-102`, `app/prompt/main.cpp:1252-1514` | Dispatcher-owned shared flags (`--on-error`, `--with-context`, `--show-context`, `--head`), sink barrier, failure policies, restore/clear/passthrough, `view.chain`. | Keep barrier in dispatcher initially; sink nodes expose the same flags through `context` (`context.clear/restore/silent` etc.). |
| Wire / parallel batches | `runtime/wire.hpp:14-30`, `app/prompt/main.cpp:449-540` | Encodes `segment_outcome` for forked children; `run_parallel` forks one child per segment and drains pipes. | Critical fork/thread-safety boundary; do not replace casually with a threaded coroutine scheduler. |
| Finalizers | `runtime/finalize.cpp:11-50`, `app/prompt/main.cpp:1084-1092`, `app/prompt/main.cpp:1220`, `app/prompt/main.cpp:1587` | Post-chain hooks run once per descriptor in argv order with final facts/text/incomplete. | Must stay after all chain work; middleware must not accidentally finalize per node. |
| Agent task/controller | `agents/task.hpp:1-220`, `agents/agent.hpp:39-126` | Lazy single-value `task<T>`, `sync_wait`, `agent_request`, `agent::run`. | Reusable primitive candidate, but lacks cancellation/scheduler and currently completes inline. |
| Agent loop | `agents/loop.cpp:187-471`, `agents/turn_driver.cpp:128-248`, `agents/bridge.hpp:41-59` | Synchronous bridge `send`, turn loop, callbacks (`io.turn`, `io.run_tools`, `io.run_native_tools`), background polling, compaction, save. | Later migration target; callbacks are the current async seam. |
| Tool-call batch in agents | `agents/tool_batch_runner.cpp:116-304` | Sequential `run_tool_calls`, repeat guard, policy/permission wiring, after-call/batch hooks, verify command. | Preserve per-turn state and hook ordering when converting to awaitables. |
| Nested execution tools | `tools/each.cpp:405-600`, `tools/each.cpp:652-860`, `tools/exec.cpp:132-232`, `tools/subagent.cpp:34-36`, `tools/subagent.cpp:77-157` | `.each` fork/exec with poll/timeout/jobs; `.exec` child command/prompt; `subagent` in-process child agent with `thread_local` depth cap. | Confirms process-level fan-out and thread-local assumptions; do not migrate to threads without redesigning these. |
| AI sink/agent entry | `tools/ai.cpp:956-1228`, `tools/ai.cpp:1937-1945` | Builds `agent_request`, opens transport, calls `sync_wait(agent->run(request))`, maps result to `result`/facts. | Bridge between dispatcher and agent layer; target sink node writes `context.out`/`context.published` and awaits the agent task. |
| ACP/MCP servers | `acp/agent.cpp:2061-2076`, `acp/agent.cpp:2393-2471`, `mcp/server.cpp:206-262` | ACP chain mode spawns a child `prompt` chain with callbacks/cancel polling; MCP stdio server handles synchronous tool calls in a loop. | Existing external protocols are synchronous; keep compatibility and test them at integration level. |
| Tests | `tests/CMakeLists.txt:1-120`, `tests/unit/*.cpp`, `tests/integration/*.sh` | Unit tests link `dana_lib`; integration scripts exercise CLI, sinks, history, MCP/ACP, file filters, etc. | Baseline safety net; add characterization/differential tests before changing execution. |

---

## 3. Current execution trace

### 3.1 Startup and chain construction

1. **Early modes** run before chain machinery: `--lsp-broker` and `--mcp-server`
   return early (`app/prompt/main.cpp:547-560`). ACP/TUI modes also exist as
   separate entry paths (`acp/agent.cpp:2393-2471`).
2. **Chain parse:** `parse_chain(argv, all_tools())` produces a flat
   `chain_result` with `prompt_invocation{name,args,body}`. `.each` consumes raw
   tokens through matching `.end`; `.exec --` consumes the rest of argv; unknown
   head shorthands error (`runtime/chaining.cpp:14-163`, `runtime/chaining.hpp:13-30`).
3. **Sink flag parse:** for every `chain_role::sink` descriptor, the dispatcher
   calls `parse_sink_args` and strips shared flags before execution
   (`app/prompt/main.cpp:879-909`, `runtime/sink.cpp:43-102`).
4. **Plan:** `plan_chain` partitions invocations into maximal normal/sink runs
   (`app/prompt/main.cpp:911-915`, `runtime/chaining.cpp:165-192`).
5. **Pre-execution passes:** help requests are answered terminally; history
   recorder is initialized; declarations run in the parent; `preflight` hooks run
   before any prompt executes (`app/prompt/main.cpp:917-948`,
   `app/prompt/main.cpp:984-1005`, `app/prompt/main.cpp:1094-1113`).

### 3.2 Single segment execution (`run_prompt`)

- `run_prompt(view, descriptor, stream)` constructs `result`, calls
  `desc.execute_fn(input, out)`, finishes streams, sanitizes `out`, moves fields
  into `segment_outcome`, and catches `tool_error` to preserve partial output,
  error text, exit code, and failure flag. It marks `stdin_consumed` whenever the
  view's stdin was piped (`app/prompt/main.cpp:303-346`).
- `result::write_stdout/write_stderr` always accumulate and tee to installed
  stream callbacks; `finish_streams` flushes framing callbacks
  (`runtime/stage.cpp:10-33`, `runtime/stage.hpp:124-155`).
- In-process child tools go through `run_sub_tool_text`, which resolves the child
  descriptor, checks capability coverage, builds a copied `facts` prior, creates a
  fresh `stdin_source`, constructs a child `view`, and invokes `execute_fn`
  directly (`runtime/stage.cpp:57-124`).

### 3.3 No-sink chain path

- Parallelism is enabled only when `count > 1`, stdin is not available, and no
  segment has file effects or `sequential` (`app/prompt/main.cpp:1132-1139`,
  `app/prompt/main.cpp:412-422`).
- Parallel execution uses `run_parallel`: one `fork()` per segment, child calls
  `run_prompt`, encodes `segment_outcome` over a pipe, parent drains all pipes and
  decodes outcomes in argv order (`app/prompt/main.cpp:479-540`,
  `app/prompt/main.cpp:449-465`).
- Sequential execution orders filter steps first via `batch_execution_order`, then
  runs segments in argv order, streaming each result live and merging published
  facts after each successful segment (`app/prompt/main.cpp:424-447`,
  `app/prompt/main.cpp:1144-1188`).
- Post-chain: outcomes are recorded, final facts are written, finalizers run once
  (`app/prompt/main.cpp:1205-1249`, `runtime/finalize.cpp:11-50`).

### 3.4 Sink chain path

- `chain_state state` accumulates text/facts/redaction/incomplete; `stdin_pending`
  tracks the spend-once pipe (`app/prompt/main.cpp:1252-1255`,
  `runtime/chain_state.hpp:15-24`).
- Normal runs are executed like the no-sink path, but with `state.text` as batch
  context and `merge_prior(state.known)` as declarations; outcomes merge into
  `state.known`, append to `state.text`, and mark `incomplete` on failure
  (`app/prompt/main.cpp:1283-1382`).
- Sinks are barriers: `current_input` prepends pending stdin, applies `--head` and
  redaction legend; `run_sink` installs `view.chain` and streaming writers;
  `update_from_sink` applies failure policy (`abort`/`skip`/continue-with-output),
  restore/clear/passthrough/append/replace rules; the run loop stops on abort
  (`app/prompt/main.cpp:1384-1514`, `app/prompt/main.cpp:1534-1581`).
- Finalizers run after the loop with `state.known`, `state.text`, and
  `state.incomplete` (`app/prompt/main.cpp:1583-1599`).

### 3.5 Tool-call execution path (agents/MCP/ACP)

- `execute_tool` performs a fixed ordered pipeline: resolve descriptor, snapshot
  fingerprint, availability, capability, agent authorization, remote execution
  (`remote_exec_fn`), argv conversion, policy authorization, background start,
  in-process `run_sub_tool`, output-schema validation, truncation
  (`runtime/tool_exec.cpp:193-409`).
- `run_tool_calls` loops sequentially over calls with one shared policy engine,
  guard, `on_start`/`on_result`, abort-on-error/deny/cancel rules, dropped-call
  note, and optional JSON report (`runtime/tool_exec.cpp:415-523`).
- Agent loop: `run_agent_loop` opens a bridge, builds catalog/snapshot, composes
  permission, constructs `tool_batch_runner`, supplies synchronous `loop_io`
  callbacks, and calls `run_turn_driver` (`agents/loop.cpp:187-471`). The turn
  driver loops over turns, calls `io.turn`, persists, runs tools via callbacks,
  compacts, and handles nudges/cancellation (`agents/turn_driver.cpp:128-248`).
- `tool_batch_runner::execute_batch` handles repeat detection, delegates to
  `run_tool_calls`, then runs after-call/after-batch hooks and optional verify
  command (`agents/tool_batch_runner.cpp:116-304`).
- Bridges expose synchronous virtual operations: `send`, `append_tool_results`,
  `is_answered`, `save` (`agents/bridge.hpp:41-59`).

### 3.6 Process-level nesting and external entry points

- `.each` builds child argv lists, forks/execs the `prompt` binary, polls pipes,
  enforces per-item timeout, and runs up to `--jobs` children (default min(items, 8),
  capped at 64) (`tools/each.cpp:435-600`, `tools/each.cpp:745-799`).
- `.exec` runs commands or child `prompt` chains through `process::command`, with
  timeout and policy checks (`tools/exec.cpp:132-232`).
- `subagent` creates a child agent and calls `run_sub_tool_text` synchronously;
  nesting depth is a `thread_local` counter capped at 3 (`tools/subagent.cpp:31-36`,
  `tools/subagent.cpp:77-135`).
- ACP chain mode runs a child `prompt` process and forwards progress/cancel
  callbacks (`acp/agent.cpp:2059-2076`). MCP stdio server handles requests
  sequentially in a `getline` loop (`mcp/server.cpp:242-260`).

---

## 4. Design decisions and open questions

### D1. Execution model: cooperative first, no implicit threads

**Confirmed:** current code is synchronous and uses `fork()` for parallel chain
batches; comments explicitly require forking before reading and a single-threaded
parent (`app/prompt/main.cpp:491-493`). Coroutine `task<T>` currently has no
scheduler (`agents/task.hpp:7-10`).

**Proposed decision:** implement the middleware chain on a **synchronous/inline
executor** first. A node's `co_task` may suspend only via awaitables that the
executor can drive; blocking calls (`process::command`, HTTP, file I/O) remain
blocking until a specific async transport/process executor is designed. Do **not**
introduce a thread pool in the first migration.

**Open:** whether the runtime ever needs a general scheduler, or whether
`fork`/process jobs remain the concurrency mechanism for chain batches. Revisit
only after a concrete latency/concurrency requirement and a fork/thread-safety
design exist.

### D2. Coroutine `co_task<T>` type, ownership, and node alias

**Confirmed:** `agents::task<T>` is lazy (`initial_suspend` suspends), stores one
value or `exception_ptr`, resumes one continuation in `final_suspend`, and rethrows
in `await_resume` (`agents/task.hpp:30-57`, `agents/task.hpp:134-153`).
`sync_wait` drives it to completion (`agents/task.hpp:205-217`).

**Proposed decision:** promote/generalize this into a runtime-owned lowercase
coroutine primitive `dana::co_task<T>` (move `agents/task.hpp` to `runtime/` and
keep `template <class T> using task = co_task<T>;` inside `dana::agents` for
source compatibility) with: move-only ownership, explicit exception propagation,
and a documented rule that coroutine parameters are not stored by reference unless
the caller guarantees lifetime. Add cancellation support as a separate design item,
not by silently changing `co_task<T>` semantics.

For middleware nodes, add a shorter alias so the node signature stays easy to
type:

```cpp
namespace dana {
    template <class T> class co_task;        // runtime coroutine primitive
    using node_task = co_task<void>;         // middleware node return type
}
```

**Decision:** the target node shape is `node_task node(context& ctx)`: all input
and output travel through `context`, and the coroutine return type carries no
separate result payload. `co_task<T>` remains general for non-node coroutines
(e.g. agent `run()` returning `co_task<agent_result>`).

### D3. Continuation is part of `context`, single-use and move-only

**Proposed decision:** there is no separate `Next next` parameter. `context` owns
the remainder of the chain as a private, move-only, single-use continuation,
exposed through a single-use awaitable accessor such as `ctx.next()`. Calling
`co_await ctx.next()` transfers control to the rest of the chain exactly once; a
node may decline to call it (short-circuit). Reusing or copying the continuation
must be impossible or fail loudly in tests. Do not assume `co_await ctx.next()` is
safe to call more than once, and do not implement it as a copyable
`std::function`-like closure.

**Open:** exact accessor spelling (`ctx.next()` vs another single-use method),
whether a node can inspect whether a continuation is present/valid, and how
short-circuit results are represented. The adapter must preserve current behavior
where every normal tool executes and sinks are ordered barriers.

### D4. `context`: merged `view` + `result` + continuation, encapsulated

**Confirmed:** the current contract deliberately separates read-only `view` and
mutable `result` (`runtime/stage.hpp:82-155`), alongside immutable `environment`,
`stdin_source`, `facts`, and `chain_state` (`runtime/stage.hpp:20-80`,
`runtime/chain_state.hpp:15-24`).

**Proposed decision:** the target node signature takes a single per-invocation
`context&`, and `view` + `result` + continuation are merged into it. **All member
fields of `context` are private**; tools interact through public accessors and
mutators so invariants (borrowed read-only state, single-use continuation,
streaming tee, result flags) stay enforceable:

- **Read accessors (from `view`):** `name()`, `args()`, `text()`, `index()`,
  `body()`, `prior()`, `env()`, `in()`, `chain()`, `head()`, `granted()`,
  `api_mode()`. These return borrowed/read-only views of dispatcher-owned state.
- **Write accessors/mutators (from `result`):** `out()` / `set_out()`, `err()` /
  `set_err()` / `append_err()`, `stderr_buffer()` / `set_stderr_buffer()`,
  `published()`, `no_clipboard()` / `set_no_clipboard()`, `clear()` /
  `set_clear()`, `restore()` / `set_restore()`, `silent()` / `set_silent()`,
  `folded()` / `set_folded()`, `stdout_streamed()`, `stderr_streamed()`,
  `stream()`, plus `write_stdout()`, `write_stderr()`, and `finish_streams()`.
- **Continuation:** a private move-only single-use continuation exposed via
  `next()` (see D3).
- **Per-invocation services (later):** cancellation/observer hooks, added only
  when their lifetime and ownership are proven.

`context` is still **not** a chain-wide god-object: it must not absorb accumulated
`chain_state`, facts-merge policy, history recording, policy-engine state, agent
session state, or global configuration. Those stay owned by the dispatcher/agent
layer. Merging `view` and `result` weakens the old compile-time read-only guarantee,
so private fields + read-only accessors are the replacement enforcement: tools
cannot directly mutate borrowed chain state or bypass streaming/result invariants.

During transition, the adapter maps a legacy `(view, result)` pair into a
`context` (or builds legacy `view`/`result` for an unmigrated `exec_fn`); there
must be one source of truth per invocation, not two copies that can diverge.

**Open:** exact ownership/lifetime of `context` (stack frame vs dispatcher-owned),
exact accessor names/return types, whether `out()` returns a mutable reference or
a setter is required, and how `published`/`stream` are moved into
`segment_outcome`. These are proven by the coroutine lifetime spike.

### D5. Error and status contract

**Confirmed:** tools throw `tool_error`/`usage_error`/`soft_error`; `run_prompt`
maps `tool_error` to `segment_outcome.failed`, exit code, partial output, and
`stderr_buffer` (`app/prompt/main.cpp:303-346`). `execute_tool` maps errors to
`tool_status` and catches `usage_error`, `tool_error`, and `std::exception`
(`runtime/tool_exec.cpp:373-408`). `co_task<T>` captures exceptions in
`unhandled_exception` and rethrows in `await_resume` (`agents/task.hpp:55-57`,
`agents/task.hpp:143-153`).

**Proposed decision:** preserve exception-based tool errors at the tool boundary;
the coroutine adapter catches exactly where the current code catches and maps to
the same outcome fields. Do not introduce a second incompatible error channel in
the first slice. Add tests for partial output, exit codes, cancellation, and
`stdin_consumed` propagation (`runtime/stage.cpp:114-122`).

### D6. Streaming and output ordering

**Confirmed:** `stream_config` installs `stdout_writer`, `stderr_writer`,
`finish_stdout`, `finish_stderr`; `result::write_stdout/write_stderr` tee chunks
and set `stdout_streamed`/`stderr_streamed` (`runtime/stage.hpp:32-45`,
`runtime/stage.cpp:10-33`). Sequential segments stream live; parallel outcomes are
emitted in argv order after completion (`app/prompt/main.cpp:1144-1204`,
`app/prompt/main.cpp:1293-1381`).

**Proposed decision:** keep writer callbacks per invocation and preserve
`finish_streams()` on both success and error paths. In the merged design these
become `context::write_stdout`, `context::write_stderr`, and
`context::finish_streams`. Middleware must not buffer or reorder streamed output
implicitly. Add explicit ordering tests before changing parallel execution.

### D7. Sink barrier ownership

**Confirmed:** sink barrier state, shared flags, failure policies, restore/clear,
and `view.chain` are implemented in the dispatcher, not in individual sinks
(`app/prompt/main.cpp:1384-1514`, `runtime/sink.cpp:43-102`).

**Proposed decision:** keep the dispatcher as the single owner of sink barrier
state during the first migration. A sink node is adapted behind the middleware
signature, and its `context` flags (`clear`, `restore`, `silent`, etc.) are still
interpreted by the existing `update_from_sink` logic. If barrier logic is later
moved into middleware, first extract it into a pure, unit-tested state machine and
keep the same policy table.

### D8. Parallel batches and process boundaries

**Confirmed:** `run_parallel` forks one process per segment and relies on
single-threaded fork safety (`app/prompt/main.cpp:479-540`). `.each` and `.exec`
already use child processes (`tools/each.cpp:435-495`, `tools/exec.cpp:190-231`).

**Proposed decision:** do not replace `fork()` with in-process coroutine
parallelism in the first migration. Introduce an executor seam around batch
execution so tests can use a deterministic inline/sequential executor, while the
production default remains the existing fork path. In-process coroutine fan-out
can be added later only with a scheduler, cancellation, and thread-safety design.

### D9. Workflow/graph layer

**Confirmed:** `chain_plan` contains only maximal `chain_run`s with `begin`, `end`,
and `sink`; no dependency edges, fan-out/fan-in nodes, or graph structures exist
(`runtime/chaining.hpp:32-47`, `runtime/chaining.cpp:165-192`). Fan-out is hidden
inside tools/processes (`.each`, `.exec`, agents), not expressed as chain graph
nodes.

**Decision:** **no explicit workflow/graph layer is justified by current
evidence.** Keep `parse_chain`/`plan_chain` as the chain model. Revisit only if a
future feature needs non-linear, cross-segment dependencies or cancellation across
parallel branches that the current run model cannot express.

### D10. Registration/compatibility strategy

**Confirmed:** tools self-register through `DANA_TOOL` and `tool_descriptor`
(`runtime/tool_registry.hpp:256-273`); `exec_fn` is mandatory for all tools and
sinks (`runtime/tool_registry.hpp:134-148`).

**Proposed decision:** add an optional middleware entry point to the descriptor (or
an adapter registry) while keeping `exec_fn` required during transition. The
dispatcher chooses middleware when present, otherwise wraps `exec_fn` in a trivial
node. This allows incremental migration and easy rollback without editing every
tool at once.

### D11. Thread-local and process-global state

**Confirmed:** `subagent` uses `thread_local int g_subagent_depth`
(`tools/subagent.cpp:34-36`); `environment` is process-wide and captured once
(`runtime/stage.hpp:18-30`); `PROMPT_INNER*` environment variables carry nested
process context (`tools/each.cpp:775-789`, `tools/exec.cpp:201-205`).

**Proposed decision:** do not move execution onto worker threads until these
thread-local/process-global assumptions are replaced with explicit context or
process isolation. In the inline model, existing behavior is preserved.

### D12. Cancellation and timeouts

**Confirmed:** per-command timeouts exist in `.each` and `.exec`
(`tools/each.cpp:570-576`, `tools/exec.cpp:219-225`); ACP polls cancellation
through a callback (`acp/agent.cpp:2073-2075`); there is no general cancellation
token in `view`/`result`/`tool_execute_options`.

**Proposed decision:** add cancellation as an explicit executor/context service
only after the adapter and task seam are stable. Preserve current timeout behavior
first; then thread cancellation through `context`, `ctx.next()`, and blocking
process/HTTP boundaries. Do not pretend cooperative cancellation interrupts
blocking calls automatically.

### Target tool examples (illustrative end state)

These snippets show how different tool types are expected to look after the
migration. They are **illustrative**: the exact `context` accessor spelling is
finalized in P1.2, and legacy tools remain behind the adapter until their own
migration TODO. Every node has the signature `node_task node(context& ctx)` (where
`using node_task = co_task<void>;`) and calls `co_await ctx.next()` **at most
once**; the continuation is owned by `context`, move-only, and single-use. All
`context` fields are private, so the examples use accessors/mutators.

#### 1. Pure normal tool (`note`)

No process or network work; reads `ctx.args()`/`ctx.in()`, writes `ctx.set_out()`,
then continues. This is the first-slice normal tool (`tools/note.cpp:9-80`).

```cpp
// tools/note.cpp — target shape
node_task node(context& ctx) {
    std::optional<std::size_t>    head_lines;
    bool                          prepend = false;
    std::vector<std::string_view> notes;

    auto const args = ctx.args();
    for (std::size_t i = 0; i < args.size(); ++i) {
        if (args[i] == "--head") {
            if (i + 1 >= args.size()) {
                throw usage_error{"Missing value for --head\n"};
            }
            head_lines = dana::text::to_size(args[++i], 0);
        } else if (args[i] == "--prepend" || args[i] == "-p") {
            prepend = true;
        } else {
            notes.push_back(args[i]);
        }
    }

    std::string output;
    if (prepend) {
        for (auto note : notes) {
            output += std::string(note) + "\n\n";
        }
        if (ctx.in()->piped()) {
            output += embed_stdin(ctx.in()->text(), head_lines);
        }
    } else {
        if (ctx.in()->piped()) {
            output += embed_stdin(ctx.in()->text(), head_lines);
        }
        if (!notes.empty()) {
            output += '\n';
        }
        for (auto note : notes) {
            output += std::string(note) + "\n\n";
        }
    }

    ctx.set_out(std::move(output));
    co_await ctx.next(); // single-use continuation; later nodes see ctx.out()
}
```

#### 2. Streaming/process normal tool (`cli`)

A blocking child process remains blocking in Phase 1; the coroutine shape only
makes the invocation awaitable. Streaming still goes through `context`'s writer so
live output and captured output stay in sync (`tools/cli.cpp:116-170`,
`runtime/stage.cpp:10-33`).

```cpp
// tools/cli.cpp — target shape (process execution still blocking in Phase 1)
node_task node(context& ctx) {
    auto head_lines = head_lines_or_throw(ctx);
    auto cmd_args   = positional_args(ctx);
    if (cmd_args.empty()) {
        throw soft_error{"prompt cli: no command provided\n" + help_text(render_help_cli)};
    }

    std::string command;
    for (std::size_t i = 0; i < cmd_args.size(); ++i) {
        if (i != 0U) {
            command += ' ';
        }
        command += cmd_args[i];
    }

    ctx.set_folded(permission::shell_input_is_read_only(nlohmann::json{{"command", command}}));

    std::array<std::string_view, 4> const argv{"bash", "-c", "eval \"$0\" 2>&1", command};
    process::command                      cmd{argv};
    cmd.stdin_data(std::string(ctx.in()->text()));
    cmd.timeout(kCliTimeout);

    head_limiter      limiter{head_lines};
    output_normalizer normalizer;
    cmd.on_stdout([&](std::string_view chunk) {
        limiter.feed(chunk, [&](std::string_view part) {
            normalizer.feed(part, [&](std::string_view text) {
                ctx.write_stdout(text);
            });
        });
    });

    auto const res = cmd.run();
    normalizer.finish([&](std::string_view text) {
        ctx.write_stdout(text);
    });

    if (res.exit_code != 0) {
        if (!ctx.out().empty() && !ctx.out().ends_with('\n')) {
            ctx.write_stdout("\n");
        }
        ctx.write_stdout(std::format("(Exited with status: {})\n", res.exit_code));
    }

    co_await ctx.next();
}
```

#### 3. Silent sink (`clear`)

Sinks still expose their dispatcher flags through `context`; the dispatcher-owned
barrier wrapper interprets `ctx.clear()`/`ctx.restore()`/`ctx.silent()` before
continuing (`tools/clear.cpp:11-50`, `app/prompt/main.cpp:1443-1514`). This is the
first-slice sink.

```cpp
// tools/clear.cpp — target shape
node_task node(context& ctx) {
    if (!ctx.args().empty()) [[unlikely]] {
        throw usage_error{"prompt clear: does not take arguments\n" + help_text(render_help_clear)};
    }

    ctx.set_no_clipboard(true);
    ctx.set_clear(true);
    co_await ctx.next(); // barrier wrapper applies clear before later nodes run
}
```

#### 4. Body-taking sink (`.each`)

The body remains raw tokens in `ctx.body()`; in Phase 1 the items still run as
child `prompt` processes, so the node is awaitable but not yet an in-process
fan-out (`tools/each.cpp:652-860`).

```cpp
// tools/each.cpp — target shape (child processes retained in Phase 1)
node_task node(context& ctx) {
    auto const opts  = parse_each_args(ctx.args());
    int const  depth = current_depth();
    if (depth >= 2) {
        throw usage_error{"prompt each: loops nested more than 2 deep (max 2)\n"};
    }
    if (ctx.body().empty() && !opts.list) {
        throw usage_error{"prompt each: a body is required (end it with .end)\n" +
                          help_text(render_help_each)};
    }

    // ctx.text() is the accumulated chain context; ctx.body() is the raw body.
    auto const matches = extract::run(ctx.text(), *sel);
    auto       items   = extract::items_to_json(matches, false);
    // ... build child argvs/env exactly as tools/each.cpp:701-799 ...

    auto const results = run_jobs(argvs, ctx.env()->exe_path.string(), jobs, opts.timeout,
                                  child_env, opts.stdin_item ? &stdin_texts : nullptr);

    // ... merge results into ctx.set_out() / ctx.err() exactly as today ...
    co_await ctx.next();
}
```

#### 5. Remote/tool-call tool (`subagent`)

`subagent` has two faces today: a chain sink placeholder (`execute_subagent_prompt`)
and a JSON tool-call executor (`remote_exec_fn = execute_subagent`)
(`tools/subagent.cpp:77-157`). In the target model, the chain face is a normal
node; the tool-call face can remain wrapped by `execute_tool` during Phase 1 and
become a tool-call node in Phase 2 (P2.2).

```cpp
// tools/subagent.cpp — chain sink face (target shape)
node_task node(context& ctx) {
    ctx.set_out("subagent is a tool: pass a JSON `agent` and `prompt` through the tool-call interface.\n");
    co_await ctx.next();
}

// Tool-call face: still invoked by execute_tool's pipeline until Phase 2.
tool_result execute_subagent(tool_call::call const& call, catalog_context const& ctx);
```

A later tool-call node may look like this, but its exact return/continuation shape
is an open design question (D2/D3), not part of the first slice:

```cpp
// Illustrative only — Phase 2+ tool-call middleware
co_task<tool_result> tool_call_node(tool_call::call call,
                                    catalog_context const& catalog) {
    // resolve/validate/authorize/policy/execute steps become composable nodes;
    // subagent's remote_exec_fn is one terminal node in that pipeline.
    co_return execute_subagent(call, catalog);
}
```

#### 6. Agent-backed AI sink (`.ai.*`)

The AI sink builds an `agent_request`, awaits the agent task instead of calling
`sync_wait` (`tools/ai.cpp:956-1228`, `tools/ai.cpp:1195-1198`), then maps the
result into `context` and continues. Until P2.4 the agent loop may still complete
inline inside that task; the call site is nevertheless awaitable.

```cpp
// tools/ai.cpp — target shape (agent loop still synchronous until P2.4)
node_task node(context& ctx) {
    loop_cli cli = parse_loop_args(ctx, parsed);
    auto     agent = agents::create_agent(cli.agent);
    if (agent == nullptr) {
        throw usage_error{"ai.agent: unknown agent '" + cli.agent + "'\n"};
    }

    // ... provider/session/display setup as in tools/ai.cpp:973-1193 ...
    agents::agent_request request{
      .chain   = &ctx, // or a narrow view adapter; exact shape finalized in P1.2
      .input   = ctx.text(),
      .config  = cli.config,
      // ...
    };

    agents::agent_result result = co_await agent->run(request);

    if (result.cancelled) [[unlikely]] {
        throw tool_error{130, "ai.agent: cancelled\n", ctx.out(), ctx.no_clipboard(), ctx.in()->piped()};
    }
    ctx.set_out(aliases.reveal(cli.config.loop.transcript ? result.transcript : result.answer));
    ctx.published().set(fact_keys::ai_provider, provider);
    ctx.published().set(fact_keys::agent, cli.agent);
    if (!ctx.out().empty()) {
        ctx.published().set(fact_keys::ai_answer, ctx.out());
    }

    co_await ctx.next();
}
```

**Example takeaway:** all tool types converge on one `node_task node(context&)`
shape (where `using node_task = co_task<void>;`), but the migration order is
deliberately uneven: simple normal/sink tools first, streaming/process/body/agent
tools later, and tool-call pipeline composition after the adapter is proven.

---

## 5. Prioritized TODO lists

Each TODO lists: **Action**, **Why**, **Files/symbols**, **Depends on**,
**Acceptance criteria**, **Risk**, **Type**.

### Phase 0 — Baseline, inventory, and design spikes

#### P0.1 Characterization tests for current chain/sink behavior
- **Action:** Add tests that pin normal batch ordering, parallel outcome order,
  sequential/filter ordering, stdin spend-once, sink failure policies
  (`abort`/`continue`/`skip`), `--with-context`, `--head`, `--show-context`,
  restore/clear/passthrough, facts merge order, finalizer timing, and streaming
  output order.
- **Why:** The migration changes execution plumbing; without a behavior baseline,
  subtle dispatcher semantics can regress silently.
- **Files/symbols:** `tests/unit/test_chaining.cpp`, `tests/unit/test_finalize.cpp`,
  `tests/unit/test_facts.cpp`, `tests/unit/test_sink.cpp`,
  `tests/integration/test_output.sh`, `tests/integration/test_clear.sh`,
  `tests/integration/test_save.sh`, `tests/integration/test_stash.sh`,
  `tests/integration/test_file_filter.sh`; behavior in
  `app/prompt/main.cpp:1132-1600`.
- **Depends on:** none.
- **Acceptance criteria:** New tests fail if sink merge policy, output order, or
  finalizer timing changes; existing Debug `ctest` passes unchanged.
- **Risk:** Low–medium (test flakiness if timing-dependent; use deterministic
  fixtures).
- **Type:** Test.

#### P0.2 Inventory every descriptor, hook, role, and nested execution path
- **Action:** Produce a table of all `DANA_TOOL` registrations with `role`,
  `stream_output`, `keeps_stdin`, `takes_body`, `files`, `sequential`,
  `preflight`/`declare`/`finalize`, guard/after hooks, `remote_exec_fn`, and
  whether execution blocks on process/network/agent work.
- **Why:** The adapter must cover all descriptor shapes; hidden hooks are the main
  source of migration surprises.
- **Files/symbols:** `runtime/tool_registry.hpp:125-222`, `tools/*.cpp`,
  `agents/*.cpp`, `mcp/*.cpp`; use `rg "DANA_TOOL|DANA_AGENT"` as input.
- **Depends on:** none.
- **Acceptance criteria:** Inventory covers every registered tool/sink and marks
  the first-slice candidates; no descriptor field is unclassified.
- **Risk:** Low.
- **Type:** Design/Inventory.

#### P0.3 Write and approve the design decisions D1–D12
- **Action:** Review the decisions above, especially task ownership, `ctx.next()`
  single-use semantics, merged `context` shape, error mapping, and keeping the fork
  boundary. Record accepted choices in this skill or a design note.
- **Why:** Prevents implementation drift and accidental API commitments.
- **Files/symbols:** this skill; relevant contracts in `runtime/stage.hpp`,
  `runtime/tool_registry.hpp`, `agents/task.hpp`.
- **Depends on:** P0.2.
- **Acceptance criteria:** Each open question has an owner/decision or is
  explicitly deferred; no unresolved question blocks P1.1–P1.4.
- **Risk:** Medium (design ambiguity).
- **Type:** Design.

#### P0.4 Coroutine lifetime/exception/continuation spike
- **Action:** Build a small test harness around a candidate `co_task<T>` /
  `node_task` and middleware node signature to verify: lazy start, move-only task,
  `co_await` nesting, exception propagation, partial result preservation, borrowed
  `context` lifetime (including merged read/write fields), and compile-time/runtime
  rejection of `ctx.next()` reuse.
- **Why:** `agents::task<T>` is minimal and has no scheduler/cancellation; reference
  coroutine parameters are a known hazard (`agents/task.hpp:193-199` has lint
  suppressions for reference parameters). The new design must not inherit
  dangling-reference risks.
- **Files/symbols:** `agents/task.hpp:30-57`, `agents/task.hpp:107-157`,
  `agents/task.hpp:205-217`; new test under `tests/unit/`.
- **Depends on:** P0.3.
- **Acceptance criteria:** Tests pass under Debug ASan; a node can short-circuit
  without calling `ctx.next()`; calling `ctx.next()` twice is impossible or fails a
  dedicated test; exceptions map to the expected outcome without leaks.
- **Risk:** High (coroutine lifetime semantics).
- **Type:** Risk-spike/Test.

#### P0.5 Fork/thread-safety spike
- **Action:** Document and test the invariant that `run_parallel` forks only from a
  single-threaded parent before any coroutine scheduler/worker threads exist;
  verify no global thread pools or async transports are started before fork.
- **Why:** Current code explicitly relies on this invariant
  (`app/prompt/main.cpp:491-493`); a coroutine runtime that spawns threads would
  make existing parallel batches unsafe.
- **Files/symbols:** `app/prompt/main.cpp:479-540`, `runtime/wire.hpp:14-30`,
  `tools/each.cpp:435-495`.
- **Depends on:** P0.3.
- **Acceptance criteria:** A test/check demonstrates parallel chain execution still
  works with the chosen task runtime; design states that any future threaded
  executor must replace or isolate fork-based batches.
- **Risk:** High (process/thread interaction).
- **Type:** Risk-spike/Test.

### Phase 1 — Runtime seam and first vertical slice

#### P1.1 Add runtime `co_task<T>` and `node_task` alias
- **Action:** Introduce a runtime-owned lowercase `dana::co_task<T>` coroutine
  primitive (promoting `agents::task<T>`) with documented ownership, exception, and
  continuation rules; keep `dana::agents::task` source-compatible via an alias; add
  `using node_task = co_task<void>;` for middleware nodes.
- **Why:** Middleware nodes need a shared coroutine type independent of the agent
  layer, while existing agent code already depends on `agents::task`; the alias
  keeps every node signature short (`node_task node(context& ctx)`).
- **Files/symbols:** `agents/task.hpp:1-220`, new `runtime/` task header/source if
  needed, `agents/plan.cpp:84-89`, `agents/build.cpp:130-131`,
  `agents/explore.cpp:35-40`, `tools/ai.cpp:1195-1198`.
- **Depends on:** P0.4.
- **Acceptance criteria:** Existing `test_agents` task tests pass; new tests cover
  move-only behavior, exception propagation, and nested `co_await`; `node_task` is
  available to tool files; no scheduler or thread pool is introduced.
- **Risk:** Medium.
- **Type:** Refactor/Test.

#### P1.2 Define merged `context`, single-use continuation, and node adapter
- **Action:** Define the per-invocation `context` that merges the old `view` read
  fields, `result` write fields, and the single-use continuation (all private,
  exposed via accessors including `ctx.next()`); keep borrowed
  chain/environment/stdin state read-only; implement an adapter that can invoke
  either a `node_task node(context&)` middleware node or an existing `exec_fn`
  (mapping legacy `view`/`result` to/from `context` without duplicating state).
- **Why:** This is the core seam for `node_task node(context&)` without rewriting
  all tools or creating a chain-wide god-object.
- **Files/symbols:** `runtime/stage.hpp:82-155`, `runtime/tool_registry.hpp:72-78`,
  `runtime/tool_registry.hpp:125-148`, `app/prompt/main.cpp:303-346`,
  `runtime/stage.cpp:57-124`.
- **Depends on:** P1.1, P0.3.
- **Acceptance criteria:** Existing tools run unchanged through the adapter; a
  test node receives the expected merged read/write fields; `ctx.next()` cannot be
  copied/reused; no chain-state/history/policy/session state is added to
  `context`; legacy `view`/`result` are not duplicated as divergent copies.
- **Risk:** Medium–high (API/lifetime design).
- **Type:** Refactor/Design.

#### P1.3 Add optional middleware entry to descriptor/execution path
- **Action:** Add an optional middleware function field (or adapter lookup) and
  route `run_prompt`/`run_sub_tool_text` through a single invocation helper that
  selects middleware when present, otherwise wraps `exec_fn`.
- **Why:** Enables incremental migration with rollback and keeps `DANA_TOOL`
  registrations valid during transition.
- **Files/symbols:** `runtime/tool_registry.hpp:125-148`,
  `app/prompt/main.cpp:303-346`, `runtime/stage.cpp:57-124`.
- **Depends on:** P1.2.
- **Acceptance criteria:** All existing tests pass with no middleware registered;
  a test descriptor with middleware executes correctly through both top-level and
  `run_sub_tool_text` paths; errors/streaming/stdin flags match the `exec_fn` path.
- **Risk:** Medium.
- **Type:** Refactor/Migration.

#### P1.4 Migrate `note` (normal tool) to middleware
- **Action:** Port `execute_note` to the middleware signature using the adapter,
  preserving argument parsing, stdin embedding, `--head`, `--prepend`, and help.
- **Why:** `note` is a simple, pure normal tool with stdin interaction and no
  process/network dependency (`tools/note.cpp:9-80`), ideal for proving the seam.
- **Files/symbols:** `tools/note.cpp:9-80`, `runtime/tool_registry.hpp:125-148`,
  `app/prompt/main.cpp:303-346`.
- **Depends on:** P1.3.
- **Acceptance criteria:** `prompt note ...`, piped stdin, `--head`, `--prepend`,
  help, history, and no-sink/sink chains match baseline; new unit test invokes the
  middleware directly.
- **Risk:** Low.
- **Type:** Migration/Test.

#### P1.5 Migrate `clear` (silent sink) through middleware while keeping barrier in dispatcher
- **Action:** Port `execute_clear` to the middleware signature; keep
  `context.clear` interpretation in `update_from_sink`.
- **Why:** Proves sink-role adaptation without moving the dispatcher-owned barrier
  (`tools/clear.cpp:11-50`, `app/prompt/main.cpp:1443-1514`).
- **Files/symbols:** `tools/clear.cpp:11-50`, `app/prompt/main.cpp:1413-1514`,
  `runtime/sink.cpp:43-102`.
- **Depends on:** P1.4.
- **Acceptance criteria:** `.clear` still clears text/facts/redaction/incomplete and
  preserves already-emitted output/clipboard; shared sink flags and `--on-error`
  behavior unchanged; integration `test_clear.sh` passes.
- **Risk:** Medium (barrier interactions).
- **Type:** Migration/Test.

### Phase 2 — Unify execution paths

#### P2.1 Route all in-process tool invocation through one adapter
- **Action:** Consolidate `run_prompt`, `run_sub_tool_text`, and tool execution
  invocation glue so middleware/`exec_fn` selection, error mapping, streaming
  finish, and stdin-consumed propagation are implemented once.
- **Why:** Divergent wrappers are where behavior drift and double-handling occur.
- **Files/symbols:** `app/prompt/main.cpp:303-346`, `runtime/stage.cpp:57-124`,
  `runtime/tool_exec.cpp:373-408`.
- **Depends on:** P1.3, P1.4, P1.5.
- **Acceptance criteria:** All existing unit/integration tests pass; code search
  shows no duplicate `execute_fn` invocation path outside the adapter.
- **Risk:** Medium.
- **Type:** Refactor.

#### P2.2 Decompose `execute_tool` pipeline into composable middleware nodes
- **Action:** Convert the fixed pipeline in `execute_tool` into ordered node
  functions (or a small node chain) while preserving exact ordering: resolve,
  snapshot, availability, capability, authorize, remote, argv, policy, background,
  sub-tool, schema validation, truncation.
- **Why:** This is the clearest place where middleware improves composability and
  testability, and it is shared by agents/MCP/ACP.
- **Files/symbols:** `runtime/tool_exec.cpp:193-409`,
  `runtime/tool_exec.hpp:104-154`, `runtime/tool_registry.hpp:125-222`.
- **Depends on:** P2.1, P0.1.
- **Acceptance criteria:** `test_executor`, `test_tool_exec`, and permission/policy
  tests pass; new tests assert step ordering and short-circuit behavior for
  unknown/unavailable/denied/background/remote calls.
- **Risk:** High (security/authorization ordering).
- **Type:** Refactor/Migration.

#### P2.3 Convert `run_tool_calls` to awaitable execution
- **Action:** Replace the sequential `for` loop with an awaitable chain/sequence
  node while preserving shared policy engine reuse, guard, `on_start`/`on_result`,
  deny/cancel abort rules, `abort_on_error`, dropped-call note, and JSON report.
- **Why:** Agent batches are the main consumer of the tool executor; this aligns
  batch execution with the middleware model.
- **Files/symbols:** `runtime/tool_exec.cpp:415-523`, `runtime/tool_exec.hpp:31-102`,
  `agents/tool_batch_runner.cpp:116-304`.
- **Depends on:** P2.2.
- **Acceptance criteria:** `test_executor`, `test_tool_exec`, `test_permission`,
  `test_policy`, and agent loop tests pass; behavior on denied/cancelled calls and
  max-call truncation unchanged.
- **Risk:** High.
- **Type:** Migration/Test.

#### P2.4 Convert agent loop/turn driver/tool batch runner to awaitables
- **Action:** Make `run_agent_loop`, `run_turn_driver`, and
  `tool_batch_runner::execute_batch` await tasks instead of synchronous callbacks,
  preserving display callbacks, background polling, repeat detection, hooks,
  verify command, compaction, and bridge save semantics.
- **Why:** `agent::run` already returns `co_task<agent_result>` (via the
  `agents::task` alias) but completes inline; this makes the agent layer genuinely
  coroutine-driven and removes callback plumbing.
- **Files/symbols:** `agents/agent.hpp:112-126`, `agents/loop.cpp:187-471`,
  `agents/turn_driver.cpp:128-248`, `agents/tool_batch_runner.cpp:116-304`,
  `agents/bridge.hpp:41-59`, `tools/ai.cpp:1195-1228`.
- **Depends on:** P1.1, P2.3.
- **Acceptance criteria:** `test_agent_loop`, `test_agents`, `test_bridge`,
  `test_context_policy`, `test_compaction`, and AI integration tests pass; no
  change to repeat guard, hook order, or cancellation result mapping.
- **Risk:** High.
- **Type:** Migration/Test.

#### P2.5 Extract sink barrier state machine into a testable component
- **Action:** Before any middleware move, extract `current_input`/`update_from_sink`
  policy logic into a pure component with tests for every merge/failure/restore/
  clear/passthrough case; keep dispatcher as caller.
- **Why:** The barrier is the most policy-dense dispatcher logic; extracting it
  first makes later middleware migration safe and reviewable.
- **Files/symbols:** `app/prompt/main.cpp:1384-1514`,
  `runtime/chain_state.hpp:15-24`, `runtime/sink.cpp:43-102`.
- **Depends on:** P0.1, P1.5.
- **Acceptance criteria:** Existing sink integration tests pass; new unit tests
  cover all merge labels and failure policies; dispatcher behavior is byte-for-byte
  identical.
- **Risk:** Medium–high.
- **Type:** Refactor/Test.

#### P2.6 Introduce an executor seam for batch execution
- **Action:** Abstract `run_parallel`/sequential batch execution behind an executor
  interface with the existing fork implementation as default and a deterministic
  inline executor for tests.
- **Why:** Enables testing coroutine execution order without changing production
  concurrency; creates a clean place for future process/async executors.
- **Files/symbols:** `app/prompt/main.cpp:412-540`, `app/prompt/main.cpp:1132-1188`,
  `app/prompt/main.cpp:1290-1354`, `runtime/wire.hpp:14-30`.
- **Depends on:** P0.5, P1.3.
- **Acceptance criteria:** All chain/integration tests pass with default executor;
  deterministic executor reproduces argv-order merging and filter-first ordering.
- **Risk:** High (concurrency semantics).
- **Type:** Refactor/Test.

### Phase 3 — Async/cancellation/cleanup

#### P3.1 Add explicit cancellation propagation
- **Action:** Define a cancellation token/service in `context`/executor and
  propagate it through `ctx.next()`, tool execution, process waits, HTTP sends, and
  agent turns; wire existing ACP cancel polling and timeouts to it.
- **Why:** Coroutine middleware only becomes useful for cancellation if blocking
  boundaries observe cancellation; current cancellation is ad hoc.
- **Files/symbols:** `acp/agent.cpp:2073-2075`, `tools/each.cpp:570-576`,
  `tools/exec.cpp:219-225`, `runtime/tool_exec.cpp:329-370`,
  `agents/turn_driver.cpp:128-248`.
- **Depends on:** P2.2, P2.4.
- **Acceptance criteria:** Cancellation tests cover pre-start, mid-process, and
  mid-agent cases; existing timeout/exit-code behavior preserved; no leaked
  coroutine frames/tasks under ASan.
- **Risk:** High.
- **Type:** Design/Refactor/Test.

#### P3.2 Streaming/order regression suite and fixes
- **Action:** Add differential tests for live streaming vs captured output,
  stderr buffering, `finish_streams`, parallel argv-order emission, and redaction
  legend placement; fix any adapter divergence.
- **Why:** Streaming callbacks are easy to lose or reorder when execution becomes
  suspendable.
- **Files/symbols:** `runtime/stage.cpp:10-33`, `app/prompt/main.cpp:97-301`,
  `app/prompt/main.cpp:1144-1204`, `app/prompt/main.cpp:1293-1381`.
- **Depends on:** P2.1, P2.6.
- **Acceptance criteria:** New tests pass; existing output/clipboard tests pass;
  no duplicate `finish_streams` calls.
- **Risk:** Medium–high.
- **Type:** Test/Refactor.

#### P3.3 Decide whether to replace fork-based parallel execution
- **Action:** Only if required by a concrete feature, design a process/worker
  executor that does not fork from a multi-threaded parent; otherwise document that
  fork remains the production parallel mechanism.
- **Why:** Avoids an unsafe thread/fork combination and unnecessary scheduler
  scope.
- **Files/symbols:** `app/prompt/main.cpp:479-540`, `tools/each.cpp:435-600`.
- **Depends on:** P0.5, P2.6, P3.1.
- **Acceptance criteria:** Decision recorded; if replaced, stress/ASan tests cover
  parallel chains, `.each`, subagents, and cancellation.
- **Risk:** High.
- **Type:** Design/Risk-spike.

#### P3.4 Remove transitional adapters and update docs/skills
- **Action:** Once all tools/hooks are migrated and parity is proven, remove
  `exec_fn` fallback/adapter and update `tool-development`, `chain-contract`,
  `agents`, and this plan.
- **Why:** Leaving dual execution paths permanently increases maintenance and
  ambiguity.
- **Files/symbols:** `runtime/tool_registry.hpp:72-78`, `tools/*.cpp`,
  `.agents/skills/tool-development/SKILL.md`, `.agents/skills/chain-contract/SKILL.md`,
  `.agents/skills/agents/SKILL.md`.
- **Depends on:** P2.2, P2.4, P3.1, P3.2.
- **Acceptance criteria:** No descriptor uses the legacy path; full Debug ctest,
  clang-format, and clang-tidy are clean; docs describe only the new contract.
- **Risk:** Medium.
- **Type:** Cleanup/Docs.

---

## 6. Test plan

### 6.1 Existing baseline to run before and after every step

Run in a `Debug` build (tests are only enabled there; `CMakeLists.txt:247-250`):

```bash
cmake -S . -B build-debug -DCMAKE_BUILD_TYPE=Debug
cmake --build build-debug -j 8
ctest --test-dir build-debug --output-on-failure
```

Also run formatting/lint from `AGENTS.md`:

```bash
clang-format --dry-run -Werror $(git ls-files '*.cpp' '*.hpp')
clang-tidy -p build $(git ls-files '*.cpp' ':!tests')
clang-tidy -p build-debug $(git ls-files 'tests/**/*.cpp')
```

### 6.2 New unit tests

| Area | Required coverage | Suggested location |
| --- | --- | --- |
| `co_task`/`node_task` lifetime | lazy start, move-only, nested `co_await`, exception rethrow, destruction of suspended task, ASan clean | `tests/unit/test_task.cpp` or extend `test_agents.cpp` |
| `ctx.next()` | single-use, move-only, short-circuit without calling it, invalid reuse rejected | new middleware test |
| `context` | merged read/write fields preserve env/stdin; borrowed chain state remains read-only; no accidental mutation of dispatcher state | new middleware test |
| Adapter parity | `exec_fn` vs middleware produce same outcome fields, errors, partial output, streaming flags, `stdin_consumed` | extend `test_executor.cpp` / new test |
| `execute_tool` order | unknown/snapshot/availability/capability/authorize/policy/remote/background/schema/truncate short-circuit order | extend `test_executor.cpp`, `test_tool_exec.cpp` |
| Batch execution | policy engine reuse, guard, on_start/on_result, deny/cancel abort, max calls, JSON report | extend `test_executor.cpp`, `test_tool_exec.cpp` |
| Sink barrier | every merge label (`append`/`replace`/`clear`/`passthrough`/`skip`/`abort`), restore, failure taint, stdin pending | new unit test around extracted state machine; `test_chaining.cpp` |
| Facts/finalize | declarations first-writer, artifacts last-writer, finalizer once in argv order, failure code mapping | `test_facts.cpp`, `test_finalize.cpp` |
| Agent loop | turn loop, native/text tool callbacks, repeat guard, hooks, verify, cancellation, background injection | `test_agent_loop.cpp`, `test_agents.cpp`, `test_bridge.cpp` |

### 6.3 Integration/differential tests

- Run all existing `tests/integration/*.sh` tests via `ctest`; especially
  `test_output.sh`, `test_clear.sh`, `test_save.sh`, `test_stash.sh`,
  `test_file_filter.sh`, `test_file_dedup.sh`, `test_exec_help.sh`,
  `test_history.sh`, `test_mcp.sh`, `test_acp.sh`, `test_ai_native.sh`,
  `test_ai_sink.sh`, `test_ai_reply.sh`.
- Add a **differential harness** that runs representative chains with legacy
  `exec_fn` and with the middleware adapter, comparing stdout, stderr, exit code,
  facts delta, history record, and clipboard behavior. Cover:
  - `prompt note`, piped stdin, `--head`, `--prepend`;
  - normal parallel batch and sequential/filter batch;
  - sink failure policies, `--with-context`, `--show-context`, `--head`,
    `.clear`, `.stash`, `.save`;
  - `.each` with multiple jobs and timeout, `.exec` child prompt chain;
  - agent `--print-prompt` and a mocked/short agent turn if available.
- Keep timing assertions out of unit tests; use deterministic inline executor for
  ordering tests and reserve fork/process tests for integration.

---

## 7. Recommended first vertical slice

**Goal:** Prove the coroutine middleware seam end-to-end for one normal tool and
one silent sink **without** changing dispatcher barrier ownership, parallel
execution, agent loops, or process-based tools.

**Slice contents**

1. **P1.1** Add the runtime `co_task<T>` primitive and `using node_task =
   co_task<void>;` alias (promoting `agents::task<T>`) with lifetime/exception
   tests.
2. **P1.2** Add merged `context` (old `view` read side + `result` write side +
   single-use continuation, all private behind accessors including `ctx.next()`)
   and the `exec_fn` adapter.
3. **P1.3** Add optional middleware entry to `tool_descriptor` and route
   `run_prompt` + `run_sub_tool_text` through one invocation helper.
4. **P1.4** Migrate `tools/note.cpp:9-80` to the middleware signature; keep
   existing behavior and tests.
5. **P1.5** Migrate `tools/clear.cpp:11-50` to the middleware signature; keep
   `ctx.clear()` handling in `app/prompt/main.cpp:1443-1514`.

**Explicit non-goals for the slice**

- No `execute_tool` pipeline decomposition yet.
- No `run_tool_calls` or agent loop conversion.
- No sink barrier move out of the dispatcher.
- No thread pool, no in-process parallel coroutine scheduler, no fork replacement.
- No graph/workflow abstraction.

**Acceptance criteria**

- Existing Debug `ctest` passes unchanged.
- New tests prove: middleware node executes through both top-level and
  `run_sub_tool_text`; `ctx.next()` is single-use; error/partial-output/streaming/stdin
  flags match legacy behavior; `.clear` still clears state and respects failure
  policies.
- ASan clean; clang-format/clang-tidy clean for touched files.
- Rollback is simply clearing the optional middleware field/using the adapter's
  legacy path.

**Why this slice first:** it exercises the real merged `context` contract
(read/write fields, stdin, streaming, sink role, dispatcher barrier) with minimal
external I/O and without destabilizing concurrency or agent state.

---

## 8. Migration decision

**Decision:** Proceed with a **staged, compatibility-first migration** to a
coroutine middleware execution seam, gated by characterization tests and the P0
spikes. Do **not** perform a big-bang rewrite, do **not** introduce a workflow/graph
layer now, and do **not** move execution to threads or replace fork-based parallel
batches in the first phases.

**Rationale (confirmed evidence):**

- The current architecture is already cleanly separated: descriptors are
  synchronous leaf functions, while the dispatcher owns chain planning, batching,
  sink barriers, output, facts, history, and finalizers
  (`runtime/tool_registry.hpp:72-78`, `app/prompt/main.cpp:865-1600`).
- Existing coroutine infrastructure is minimal and agent-local
  (`agents/task.hpp:1-220`), so a runtime seam can be introduced incrementally.
- Concurrency is process-based in chain batches and nested tools
  (`app/prompt/main.cpp:479-540`, `tools/each.cpp:435-600`), making an immediate
  coroutine scheduler/fork replacement high-risk and unjustified.
- The chain model is linear with barrier runs, not a graph
  (`runtime/chaining.cpp:165-192`); an explicit workflow layer has no current
  evidence-based requirement.

**Conditions/gates before Phase 2:**

1. P0.1 characterization tests and P0.2 inventory complete.
2. P0.4 lifetime/exception/continuation spike and P0.5 fork/thread-safety spike
   pass.
3. P1 vertical slice (`note` + `clear`) passes full Debug `ctest`, ASan,
   clang-format, and clang-tidy.
4. Design decisions D1–D12 have explicit accepted answers for task ownership,
   `ctx.next()` single-use, `context` shape, error mapping, and barrier ownership.

**Revisit triggers:**

- A concrete need for non-linear segment dependencies or cross-branch cancellation
  would justify designing an explicit workflow/graph layer.
- A concrete need for true async I/O/concurrency would justify a scheduler/process
  executor design, together with replacing fork/thread-local assumptions.
- If a blocking boundary cannot be adapted cleanly, keep the legacy `exec_fn` path
  for that tool rather than forcing a partial coroutine rewrite.

---

## Top next actions (dependency order)

1. **Review/approve D1–D12** (especially `ctx.next()` single-use, merged `context`,
   inline executor, keep dispatcher barrier/fork initially).
2. **Add characterization tests** for chain ordering, sink policies, facts,
   finalizers, stdin, streaming (P0.1).
3. **Inventory all descriptors/hooks/roles/nested paths** (P0.2).
4. **Run coroutine lifetime/exception/continuation spike** under Debug ASan (P0.4).
5. **Run fork/thread-safety spike** and document the parallel-batch invariant
   (P0.5).
6. **Implement runtime `co_task<T>` and `node_task` alias** with compatibility
   alias (P1.1).
7. **Define merged `context`, single-use `ctx.next()`, and `exec_fn` adapter**
   (P1.2).
8. **Add optional middleware descriptor path** and route `run_prompt` /
   `run_sub_tool_text` through one invocation helper (P1.3).
9. **Migrate `note` and `clear`** as the first vertical slice and run full
   Debug tests/format/lint (P1.4–P1.5).
10. **Gate review:** only after the slice passes, start Phase 2 (`execute_tool`
    pipeline and `run_tool_calls`) with P2.2/P2.3.
