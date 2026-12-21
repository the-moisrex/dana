---
name: coroutine-middleware-migration-plan
description: Audit-only migration plan for moving dana's synchronous tool/chain/agent execution to a coroutine middleware design (`node_task node(context& ctx)`, where `using node_task = co_task<void>`), with `view`/`result`/`Next` merged into `context`, typed `co_yield` output events, registration-time hooks (`on_tool`/`on_input`/`on_output`/`on_exit`), direct context operations (`ctx.clear()`) with no sink/barrier role marking and sequential execution as the default, agents as ordinary node functions with node-owned loops (no agent class/spec/config/runtime/standard_loop/repo awareness), in-process `.each` body execution, `--head` as universal output-only, flattened plan/cursor introspection, and a single-threaded async event-loop executor (epoll, timers, libcurl multi, async process). Use for reviewing sequencing, risks, tests, target tool/agent examples, and the first vertical slice before implementation.
---

# Coroutine Middleware Migration Plan — Audit Only

**Status:** implementation in progress (P1–P2 complete; Phase 3 primitives implemented, wiring pending). See "Implementation status and deviations" at the end.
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
   the monotonic chain cursor (`Next`, exposed as `next()`/`next_all()`). Keep the legacy
   `view`/`result`/`exec_fn` contract alive behind an adapter during transition.
3. Prove the design with one normal tool and one context-clearing tool end-to-end.
4. Migrate the shared execution paths (`run_prompt`, `run_sub_tool_text`,
   `execute_tool`, `run_tool_calls`) before touching agent loops or step-boundary
   policy.
5. Keep the dispatcher's sequential step boundary, legacy fork-based parallel
   batches, and child process behavior until parity tests and explicit
   scheduling/cancellation designs justify changing them.
6. Add a single-threaded event-loop executor (epoll, timers, libcurl multi, async
   process awaitables) after the seam, with no worker threads by default (D17).

**Do not** add a general workflow/graph engine now. The current evidence shows a
linear chain with sequential steps and legacy process-level fan-out; a graph layer
would add state and scheduling complexity without a demonstrated non-linear
dependency (`runtime/chaining.cpp:165-192`, `app/prompt/main.cpp:1132-1188`,
`app/prompt/main.cpp:1534-1581`).

**Main risks**

- Coroutine lifetime/reference hazards around borrowed `context` data (the merged
  read/write fields must not outlive the invocation frame).
- Chain cursor monotonicity/re-entrancy ambiguity; `co_await ctx.next*()` must
  advance forward only, never go backward, and must return through the dispatcher
  step boundary.
- Blocking I/O remains blocking under cooperative coroutines; coroutines alone do
  not create asynchrony or zero-cost execution.
- `fork()` after threads/coroutine schedulers is unsafe; current parallel execution
  deliberately forks before reading and expects a single-threaded parent
  (`app/prompt/main.cpp:491-493`).
- Preserving context failure policies, streaming order, facts merge rules, partial
  error output, spend-once input behavior, and finalizer timing.

---

## 2. Repository map

| Area | Files / symbols | Current responsibility | Migration relevance |
| --- | --- | --- | --- |
| Build | `CMakeLists.txt:8-10`, `CMakeLists.txt:39-58`, `CMakeLists.txt:97-182`, `CMakeLists.txt:224-249` | C++26, shared `dana_lib`, self-registering tool/extractor/compressor/agent/ACP/MCP sources, four executables, Debug tests. | New runtime files must be added to `dana_lib`; keep static registration and executable boundaries intact. |
| CLI / dispatcher | `app/prompt/main.cpp:547-560`, `app/prompt/main.cpp:865-911`, `app/prompt/main.cpp:984-1113`, `app/prompt/main.cpp:1132-1600` | Early modes (`--lsp-broker`, `--mcp-server`), chain parse, sink flags, declarations, preflight, no-sink/sink execution, output, history, finalizers. | Primary orchestration code; migration must replace internals without changing observable ordering/policies. |
| Chain parsing/planning | `runtime/chaining.hpp:13-47`, `runtime/chaining.cpp:14-163`, `runtime/chaining.cpp:165-192` | Flat `prompt_invocation` list; `.each` bodies and `.exec --` escape; partition into maximal normal/sink `chain_run`s. | Confirms no graph model exists today; keep this plan model unless a concrete DAG need appears. Target `.each` parses a structured body sub-plan with an explicit `.end` boundary (D18). |
| Stage contract | `runtime/stage.hpp:20-155`, `runtime/stage.hpp:161-181`, `runtime/stage.hpp:237-260`, `runtime/stage.cpp:10-33`, `runtime/stage.cpp:57-124` | `environment`, `stream_config`, spend-once `stdin_source`, read-only `view`, mutable `result`, `declaration`, `finalize_view`, in-process `run_sub_tool*`. | Target design merges `view` + `result` into one per-invocation `context`, outputs typed `co_yield` events with streaming, and still does not collapse unrelated state (facts/chain/history/policy/session) into it. |
| Tool registry | `runtime/tool_registry.hpp:72-78`, `runtime/tool_registry.hpp:125-222`, `runtime/tool_registry.hpp:256-273` | `tool_descriptor`, synchronous `exec_fn`, hooks (`preflight`, `declare`, `finalize`, guards, after-call/batch), role/flags, capability/remote fields, `DANA_TOOL`. | Adapter seam lives here; existing descriptor fields are the compatibility contract. |
| Single-call executor | `runtime/tool_exec.hpp:104-154`, `runtime/tool_exec.cpp:193-409`, `runtime/tool_exec.cpp:415-523` | Resolve/snapshot/availability/capability/authorize/policy/remote/argv/background/sub-tool/schema/truncate pipeline; sequential batch runner with policy engine reuse. | Good candidate for composable middleware after the adapter exists; preserve exact step order and error statuses. |
| Chain state/facts | `runtime/chain_state.hpp:15-24`, `runtime/facts.hpp:158-205`, `app/prompt/main.cpp:1007-1060` | Accumulated text/facts/redaction/incomplete flag; declarations first-writer wins, artifacts last-writer wins. | State ownership and merge timing must remain deterministic; parallel batches currently merge in argv order. |
| Sink layer | `runtime/sink.hpp:16-44`, `runtime/sink.cpp:43-102`, `app/prompt/main.cpp:1252-1514` | Dispatcher-owned shared flags (`--on-error`, `--with-context`, `--show-context`, legacy `--head` input trimming), sink barrier, failure policies, restore/clear/passthrough, `view.chain`. | Keep step boundary in dispatcher initially; remove `chain_role::sink`/barrier marking, parse shared context flags universally, and use direct context operations (`ctx.clear()`, `ctx.replace_context()`, etc.) with sequential execution as the default (D7). Target `--head` is output-only (D14). |
| Wire / parallel batches | `runtime/wire.hpp:14-30`, `app/prompt/main.cpp:449-540` | Encodes `segment_outcome` for forked children; `run_parallel` forks one child per segment and drains pipes. | Critical fork/thread-safety boundary; do not replace casually with a threaded coroutine scheduler. |
| Finalizers | `runtime/finalize.cpp:11-50`, `app/prompt/main.cpp:1084-1092`, `app/prompt/main.cpp:1220`, `app/prompt/main.cpp:1587` | Post-chain hooks run once per descriptor in argv order with final facts/text/incomplete. | Must stay after all chain work; middleware must not accidentally finalize per node. |
| Agent task/controller | `agents/task.hpp:1-220`, `agents/agent.hpp:39-126` | Lazy single-value `task<T>`, `sync_wait`, `agent_request`, `agent::run`. | Promote task to runtime `co_task`; agent classes are replaced by ordinary node functions (D16). |
| Agent loop | `agents/loop.cpp:187-471`, `agents/turn_driver.cpp:128-248`, `agents/bridge.hpp:41-59` | Synchronous bridge `send`, turn loop, callbacks (`io.turn`, `io.run_tools`, `io.run_native_tools`), background polling, compaction, save. | Turn mechanics become `ai::session::turn`; agent nodes own their loops directly; no `standard_loop`, config/spec, or repo awareness (D16). |
| Tool-call batch in agents | `agents/tool_batch_runner.cpp:116-304` | Sequential `run_tool_calls`, repeat guard, policy/permission wiring, after-call/batch hooks, verify command. | Preserve per-turn state and hook ordering when converting to awaitables. |
| Nested execution tools | `tools/each.cpp:405-600`, `tools/each.cpp:652-860`, `tools/exec.cpp:132-232`, `tools/subagent.cpp:34-36`, `tools/subagent.cpp:77-157` | `.each` fork/exec with poll/timeout/jobs; `.exec` child command/prompt; `subagent` in-process child agent with `thread_local` depth cap. | Confirms process-level fan-out and thread-local assumptions; target `.each` runs its body in-process via a structured body sub-plan/cursor (D18); `.exec` keeps process execution; do not migrate to threads without redesigning these. |
| AI sink/agent entry | `tools/ai.cpp:956-1228`, `tools/ai.cpp:1937-1945` | Builds `agent_request`, opens transport, calls `sync_wait(agent->run(request))`, maps result to `result`/facts. | Replace with agent node functions that open `ai::session`, run node-owned loops, yield answer, and write `context` (D16). |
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
   Target: `.each` bodies become structured sub-plans with an explicit `.end`
   boundary (D18).
3. **Sink flag parse:** for every `chain_role::sink` descriptor today, the
   dispatcher calls `parse_sink_args` and strips shared flags before execution
   (`app/prompt/main.cpp:879-909`, `runtime/sink.cpp:43-102`). Target: shared
   context flags are parsed universally for every invocation; no sink/barrier
   marking (D7).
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
- Sink-marked invocations run through `current_input` (prepends pending stdin,
  applies legacy `--head` input trimming and redaction legend; target `--head` is
  output-only, D14), `run_sink` (installs `view.chain` and streaming writers),
  and `update_from_sink` (failure policy `abort`/`skip`/continue-with-output,
  restore/clear/passthrough/append/replace rules); the run loop stops on abort
  (`app/prompt/main.cpp:1384-1514`, `app/prompt/main.cpp:1534-1581`). Target:
  no sink/barrier marking; every invocation is a sequential step with direct
  context operations (D7).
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
  capped at 64) (`tools/each.cpp:435-600`, `tools/each.cpp:745-799`). Target:
  in-process body sub-plan/cursor with no child `prompt` processes (D18).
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

### Quick reference (target contract)

```cpp
// Node shape
node_task node(context& ctx);                 // using node_task = co_task<void>;

// Typed output events (directly in dana; no new namespaces)
struct out_event   { std::string_view text; };
struct err_event   { std::string_view text; };
struct input_event { std::string_view text; };
using output_event = std::variant<out_event, err_event /*, progress_event, ... */>;

inline out_event out(std::string_view text) { return {text}; }
inline err_event err(std::string_view text) { return {text}; }

// Node body
co_yield chunk;                // out_event
co_yield out(chunk);           // out_event
co_yield err(chunk);           // err_event
co_await ctx.next();           // run next invocation only, then resume caller
co_await ctx.next_all();       // run all remaining invocations, then resume

// Callback bridge (unconverted tools only)
ctx.emit(out_event{chunk});    // or ctx.emit(chunk)
ctx.emit(err_event{chunk});

// Registration-time hooks (separate registry from tool_descriptor)
register_hook<on_tool>(&tool_hook);
register_hook<on_input,  input_event>(&input_filter);
register_hook<on_output, out_event>(&head_filter);
register_hook<on_output, err_event>(&err_filter);
register_hook<on_exit>(&exit_hook);
```

| ID | One-line decision | Main example/test |
| --- | --- | --- |
| D1 | Inline/synchronous executor first; no thread pool. | P0.5, P2.6 |
| D2 | Runtime `co_task<T>`; `using node_task = co_task<void>;`. | P0.4, P1.1 |
| D3 | `Next` merged into `context` as a monotonic chain cursor with `next()` and `next_all()`. | D3, P0.6 |
| D4 | `context` merges `view` + `result` + continuation; private fields, public accessors. | D4 table, P1.2 |
| D5 | Preserve exception-based tool errors at the adapter boundary. | P1.2, P2.1 |
| D6 | Output is typed `co_yield` events (`out_event`, `err_event`, ...) with streaming. | D6 table, P0.6 |
| D7 | Dispatcher keeps step-boundary ownership; no sink/barrier role marking; direct context operations; sequential execution default. | P1.5, P2.5 |
| D8 | Keep legacy fork parallel batches during migration behind executor seam; target sequential default; optional `parallel_safe` later. | P0.5, P2.6 |
| D9 | No workflow/graph layer now. | D9 |
| D10 | Optional middleware entry; legacy `exec_fn` adapter during migration. | P1.3 |
| D11 | No worker threads until thread-local/process-global assumptions are replaced. | P0.5 |
| D12 | Cancellation later, threaded through context/executor/blocking boundaries. | P3.1 |
| D13 | Separate registration-time hooks: `on_tool`, typed `on_input`/`on_output`, `on_exit`; no `on_sink`. | D13 |
| D14 | Universal cosmetic flags parsed once; `--head` is output-only via an `on_output` filter (never input). | D14, P2.9 |
| D15 | Flattened plan/cursor introspection accessors on `context`; no barrier marking; no wrapper structs. | D15, P2.7 |
| D16 | Agents are ordinary node functions; no agent class/spec/config/runtime/loop engine/`standard_loop`; node-owned loops; no repo awareness. | D16, P2.11 |
| D17 | Single-threaded async event-loop executor (epoll, timers, libcurl multi, async process); no worker threads by default; legacy fork batches kept initially. | D17, P3.5–P3.8 |
| D18 | `.each` runs its body in-process via a structured body sub-plan/cursor; sequential items first, coroutine fan-out later; no child `prompt` processes. | D18, P2.12 |

### D1. Execution model: cooperative first, no implicit threads

**Confirmed:** current code is synchronous and uses `fork()` for parallel chain
batches; comments explicitly require forking before reading and a single-threaded
parent (`app/prompt/main.cpp:491-493`). Coroutine `task<T>` currently has no
scheduler (`agents/task.hpp:7-10`).

**Proposed decision:** implement the middleware chain on a **synchronous/inline
executor** first, then add a **single-threaded event-loop executor** (D17) for
async I/O. A node's `co_task` may suspend only via awaitables that the executor
can drive; blocking calls (`process::command`, libcurl easy, file I/O) remain
blocking until their async primitive is implemented. Do **not** introduce a
thread pool by default.

**Open:** whether a bounded offload thread pool is ever needed for blocking
libraries that cannot be made async; revisit only with a concrete requirement and
the fork/thread-safety rules in D17.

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

### D3. Continuation is a chain cursor inside `context`

**Proposed decision:** there is no separate `Next next` parameter and no layered
continuation stack. `context` holds a private **borrowed cursor** into the linear
invocation plan (plan pointer + current index) and exposes two monotonic range
operations:

| Operation | Runs | Returns to caller |
| --- | --- | --- |
| `co_await ctx.next()` | Exactly the next invocation in plan order, with its step boundary | After that one invocation finishes |
| `co_await ctx.next_all()` | All remaining invocations, with all step boundaries | After the remaining pipeline finishes |

```text
Chain: A -> B -> C -> D

From A:
  next()       runs B, returns to A; when A returns, dispatcher continues at C
  next_all()   runs B, C, D, returns to A after pipeline done
```

**Cursor rules**

- The cursor is repeatable and monotonic: calls can be repeated or mixed
  (`next()` twice, `next()` then `next_all()`, etc.); each advances forward and
  never goes backward. Advancing past the end is a defined no-op or error.
- When the caller returns, the dispatcher continues from the current cursor unless
  it is at the end. If a node calls no `next*` operation, the chain short-circuits
  and the dispatcher stops (or applies the relevant policy).
- `next()` does **not** directly invoke the next tool. It hands control to the
  dispatcher, which owns the step boundary.

**Step boundary and re-entrancy**

- Before running a requested range, the dispatcher flushes the caller’s current
  output pipeline so the caller’s pre-`next*` chunks are complete before the next
  invocation’s output.
- Every executed invocation gets: output pipeline flush/finish, step-boundary
  work (facts/chain-state merge, failure policy), then the next step.
- The dispatcher must support re-entrant range execution from inside a node (a
  node calls `next*`, the dispatcher runs that range, then returns to the caller).
- Hooks do not own continuations. `on_tool` hooks run before/after each executed
  invocation (D13); they never call `next*` to reach an inner layer.

### D4. `context`: merged `view` + `result` + continuation, encapsulated

**Confirmed:** the current contract deliberately separates read-only `view` and
mutable `result` (`runtime/stage.hpp:82-155`), alongside immutable `environment`,
`stdin_source`, `facts`, and `chain_state` (`runtime/stage.hpp:20-80`,
`runtime/chain_state.hpp:15-24`).

**Proposed decision:** the target node signature takes a single per-invocation
`context&`, and `view` + `result` + continuation are merged into it. **All member
fields of `context` are private**; tools interact through public accessors and
mutators so invariants (borrowed read-only state, monotonic chain cursor,
streaming tee, result flags) stay enforceable.

| Group | Accessors (illustrative spelling; finalized in P1.2) | Notes |
| --- | --- | --- |
| Read (from `view`) | `name()`, `args()`, `text()`, `index()`, `body()`, `prior()`, `env()`, `input()`, `chain()`, `head()`, `granted()`, `api_mode()` | Borrowed/read-only. `input()` returns spend-once `input_source` (`available()`, `text()`, `spend()`). |
| Captured output (read-only) | `out()`, `err()`, `diagnostic_buffer()`, `out_streamed()`, `err_streamed()`, `stream()` | Filled by executor from yielded/emitted typed events. Tools normally use `co_yield` (D6). |
| Callback bridge | `emit(out_event{chunk})`, `emit(chunk)`, `emit(err_event{chunk})` | For tools not yet converted to `co_yield`; feeds the same typed pipeline. |
| Result mutators | `published()`, `no_clipboard()`/`set_no_clipboard()`, `silent()`/`set_silent()`, `folded()`/`set_folded()` | Legacy `set_out()`/`set_err()` shims only during transition. |
| Chain context mutation | `clear()`, `replace_context(...)`, `append_context(...)`, `restore(...)` | Direct, immediate, non-transactional operations on accumulated chain context (D7); not deferred boolean flags. Tools must do fallible work before mutating. `clear()` clears chain text/facts/redaction/failure taint, not `ctx.out()` or already-emitted output. |
| Continuation | `next()`, `next_all()` | Private borrowed chain cursor (`plan* + index`); monotonic range operations (D3). |
| Plan/cursor introspection | `previous_tool()`, `next_tool()`, `at_end()`, `at_body_end()` | Flattened read-only accessors; no wrapper structs (D15). No barrier/sink role marking. Legacy sink names may be adapter aliases during migration. |
| Presentation | `presentation()`, `head_lines()` | Universal cosmetic flags stripped from `args()`; `--head` is output-only (D14). |
| Async services | `executor()` | Single-threaded event-loop executor for async primitives (D17). |

```cpp
// Target shape at a glance
node_task node(context& ctx) {
    co_yield ctx.input()->text();   // out_event
    co_yield err("warning\n");      // err_event
    co_await ctx.next();            // run next invocation, then resume caller
}
```

`context` is still **not** a chain-wide god-object: it exposes controlled
chain-context mutators (`clear()`, `replace_context()`, `append_context()`,
`restore()`) but must not absorb facts-merge policy, history recording,
policy-engine state, agent session state, or global configuration. Those stay
owned by the dispatcher/agent layer. Merging `view` and `result` weakens the old
compile-time read-only guarantee, so private fields + read-only accessors are the
replacement enforcement: tools cannot directly mutate borrowed chain state or
bypass streaming/result invariants.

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

### D6. Typed `co_yield` output events and streaming

**Confirmed:** current code names channels after OS streams: `stream_config`
installs `stdout_writer`, `stderr_writer`, `finish_stdout`, `finish_stderr`;
`result::write_stdout/write_stderr` tee chunks and set
`stdout_streamed`/`stderr_streamed` (`runtime/stage.hpp:32-45`,
`runtime/stage.cpp:10-33`). Sequential segments stream live; parallel outcomes are
emitted in argv order after completion (`app/prompt/main.cpp:1144-1204`,
`app/prompt/main.cpp:1293-1381`).

**Decision:** output is a stream of **typed event structs**, not a runtime
`kind` enum. Future events may carry different payloads (progress, artifact,
etc.), so the C++ type is the discriminator. All types live directly in `dana`
(no new namespaces).

```cpp
struct out_event   { std::string_view text; };
struct err_event   { std::string_view text; };
struct input_event { std::string_view text; };

// Future structured events fit the same model, e.g.:
// struct progress_event { double fraction; std::string_view label; };

using output_event = std::variant<out_event, err_event /*, progress_event, ... */>;

inline out_event out(std::string_view text) { return {text}; }
inline err_event err(std::string_view text) { return {text}; }
```

**Node-side shortcuts** (`node_task` promise supports `co_await` and typed
`co_yield` overloads):

```cpp
co_yield chunk;                // shorthand -> out_event{chunk}
co_yield out(chunk);           // out_event
co_yield err(chunk);           // err_event
co_yield progress_event{0.5, "building"}; // future typed event
```

**Executor streaming loop** (one suspension per yielded event):

```text
co_yield event
  -> std::visit to typed handler
  -> matching typed on_output hooks (e.g. out_event)
  -> append to typed captured bucket
  -> forward to typed live writer when streaming
  -> resume node
```

| Concern | Typed-event rule |
| --- | --- |
| Routing | `std::visit` over `output_event`; each event type has its own handler/bucket/writer. |
| Captured buckets | `ctx.out()` / `ctx.err()` are convenience accessors for `out_event` / `err_event` buckets. Future event types get their own buckets without OS-stream names. |
| Live streaming | `stream_config` writers/finishers/flags keyed by event type; dispatcher owns finishing/flushing at the step boundary before advancing via `ctx.next*()`. |
| Hooks | `on_output` registered per event type (`out_event`, `err_event`, ...); see D13. |
| Parallel segments | Live flags stay false; chunks accumulate only and dispatcher emits outcomes in argv order. |
| Chunk lifetime | Yielded `string_view` must remain valid until the coroutine resumes (or be owned by the promise). P0.6 verifies temporaries; see `cli` example's `auto status`. |
| Callback tools | `co_yield` cannot appear inside a normal callback lambda; unconverted tools call `ctx.emit(out_event{chunk})` / `ctx.emit(chunk)` / `ctx.emit(err_event{chunk})` into the same typed pipeline. |
| Extension | Add a struct + variant alternative + handler/visitor branch. If GUI/serialization needs a stable id/name, derive it from the type via `event_traits<E>::name`; the C++ type stays the source of truth. |

**Callback-to-coroutine path:** converting `.cli` etc. requires an incremental/
pull driver (e.g. process `read_chunk()` instead of `run()` + `on_stdout`
callbacks). Blocking reads remain blocking between yields.

**Input:** `ctx.input()` returns spend-once `input_source` (`available()`, `text()`,
`spend()`). `on_input` hooks receive typed `input_event` (D13); the adapter maps
current `stdin_source`/`in_of()` machinery to it.

**Hook pipelines (see D13):** typed `on_input` filters run when input is
materialized; typed `on_output` filters run on every yielded/emitted event before
capture + live writer. Hooks are registered at registration time; stateful filters
create per-invocation state so parallel/forked runs stay isolated.

### D7. Step-boundary ownership, direct context operations, and removing sink/barrier marking

**Confirmed:** barrier state, shared flags, failure policies, restore/clear, and
`view.chain` are implemented in the dispatcher, not in individual tools
(`app/prompt/main.cpp:1384-1514`, `runtime/sink.cpp:43-102`). Today the only
marker is `chain_role::sink` on the descriptor, and `result::clear`/`restore`/
`silent` are deferred flags interpreted by `update_from_sink`. `chain_role::sink`
is used mainly for run partitioning (`runtime/chaining.cpp:183-185`), shared-flag
parsing (`app/prompt/main.cpp:897-908`), help handling (`:920`), history role
strings (`:970`), and a registry check (`runtime/tool_registry.cpp:175`). "Sink"
is not "clears context": only `.clear`/`.flush` clear, while other sinks
replace/append/passthrough/restore.

**Proposed decision:** remove `chain_role::sink` and the `barrier` capability
entirely. **Every node is an ordinary sequential step** through the dispatcher
step loop; "barrier" is simply the implicit step boundary, not a descriptor
property. Any node may read or mutate chain context via direct operations. No
descriptor marking is required for sinks or barriers.

- Shared context flags (`--on-error`, `--with-context`, `--show-context`) are
  parsed/stripped universally before each invocation and exposed on `context` (no
  `accepts_context_flags` gating).
- Keep behavior flags `stream_output`, `keeps_stdin`, `takes_body`, `record`; drop
  `append_context` as a descriptor flag in favor of direct `ctx.append_context()`.
- Target execution is sequential by default. Legacy fork-based parallel batches
  remain during migration behind the executor seam (D8); an opt-in `parallel_safe`
  capability may be added later only if parallel batches are kept (P3.8).
- Agents are ordinary node functions (D16), not marked barriers.

**Direct context operations:** replace deferred sink flags with direct methods:

```cpp
ctx.clear();                    // immediately clear accumulated chain context
ctx.replace_context(out);       // make this output the new accumulated context
ctx.append_context(out);        // append to accumulated chain context
ctx.restore(snapshot);          // restore a saved chain state
ctx.suppress_output();          // silent tap: keep output out of live emission
```

`ctx.clear()` clears accumulated chain **context** — text, facts, redaction flag,
and failure taint — not `ctx.out()`, already-emitted output, or the clipboard.
It mutates directly rather than setting a boolean for the dispatcher to read.

**Direct mutation rule:** context mutations are immediate and **not**
transactional; the dispatcher does not snapshot or roll back chain state around an
invocation. Tools must perform fallible work before mutating chain context:

- `.clear` validates arguments before `ctx.clear()` (`tools/clear.cpp:11-21`).
- `.flush` writes the file before `ctx.clear()` (`tools/save.cpp:438-440`), so a
  failed write leaves the context intact.
- `.stashed` reads/validates the stash and builds the restored state before
  `ctx.restore()` (`tools/stashed.cpp:140-164`).

A failed invocation keeps whatever mutations it already applied; failure policy,
facts merge, and output flush still happen at the dispatcher step boundary.

**Ordering with `next*` (D3):**

- A node performs its context operations before calling any `next*` operation.
- When a node calls `next()` or `next_all()`, the dispatcher applies failure
  policy/facts/flush at the step boundary **before** running the requested range.
- If a node returns without calling any `next*`, the dispatcher still applies the
  step boundary before stopping the chain.
- Proposed hook order: `on_tool` before hooks -> node body -> dispatcher step
  boundary -> `on_tool` after hooks -> next step. If the node calls `next*` inside
  its body, the boundary runs before that range; the body resumes after the range,
  and after hooks run when the body returns. Code after `next*` must not rely on
  changing context state for steps already executed.

### D8. Parallel batches and process boundaries

**Confirmed:** `run_parallel` forks one process per segment and relies on
single-threaded fork safety (`app/prompt/main.cpp:479-540`). `.each` and `.exec`
already use child processes (`tools/each.cpp:435-495`, `tools/exec.cpp:190-231`).

**Proposed decision:** the target default is **sequential execution** through the
dispatcher step loop, with no barrier/sink marking (D7). During migration, keep
the legacy fork-based parallel batches behind the executor seam (P2.6) so
behavior stays compatible; add an opt-in `parallel_safe` descriptor capability
only if parallel batches are preserved after P3.8. The single-threaded event-loop
executor (D17) keeps legacy fork safe because no worker threads exist; in-process
coroutine fan-out can replace fork only in P3.8 after a shared-state audit,
cancellation, and deterministic ordering tests. `.each` stops using child
processes entirely (D18).

### D9. Workflow/graph layer

**Confirmed:** `chain_plan` contains only maximal `chain_run`s with `begin`, `end`,
and `sink`; no dependency edges, fan-out/fan-in nodes, or graph structures exist
(`runtime/chaining.hpp:32-47`, `runtime/chaining.cpp:165-192`). Fan-out is hidden
inside tools/processes (`.each`, `.exec`, agents), not expressed as chain graph
nodes. Target `.each` bodies are nested sub-plans with an explicit `.end` boundary
(D18), still not a graph.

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

**Proposed decision:** the single-threaded event-loop executor (D17) preserves
existing `thread_local`/process-global assumptions; do not move execution onto
worker threads until they are replaced with explicit context or process isolation.
Target `.each` no longer uses `PROMPT_INNER*` because its body runs in-process
(D18); `.exec` may keep child-process env context. If an optional offload pool is
ever added, fork parallel batches before starting it and audit every
`thread_local`/global.

### D12. Cancellation and timeouts

**Confirmed:** per-command timeouts exist in `.each` and `.exec`
(`tools/each.cpp:570-576`, `tools/exec.cpp:219-225`); ACP polls cancellation
through a callback (`acp/agent.cpp:2073-2075`); there is no general cancellation
token in `view`/`result`/`tool_execute_options`.

**Proposed decision:** cancellation is part of the async executor design (D17):
a `cancel_source`/`cancel_token` carried by `context`/executor, checked by every
async awaitable. Process awaitables kill the child; libcurl multi removes the
handle; timers wake waiters. Preserve current `.each`/`.exec` timeout behavior
first, then migrate it to `with_timeout`/timers (`.each` item timeouts apply to
in-process body execution, D18). Do not pretend cooperative cancellation
interrupts calls that are still blocking.

### D13. Registration-time hooks (`on_tool`, `on_input`, `on_output`, `on_exit`)

**Confirmed:** existing descriptor hooks (`preflight`, `declare`, `finalize`,
guards, after-call/batch) are registered with each tool and run at fixed points
(`runtime/tool_registry.hpp:125-222`); finalizers run once per descriptor after the
chain (`runtime/finalize.cpp:11-50`). There is no cross-cutting execution hook
layer today.

**Decision:** keep two layers. Tool-specific hooks stay on `tool_descriptor`.
Cross-cutting hooks live in a separate registration-time hook registry (same
startup/static-registration phase as `DANA_TOOL`, but not tools and not shown in
the tool catalog). `on_input`/`on_output` match the typed event model in D6.

| Hook | Shape | Runs | Purpose |
| --- | --- | --- | --- |
| `on_tool` | Pre/post invocation hook | Before/after every invocation step | Timing/logging/observation, context inspection, optional pre-hook short-circuit. Does **not** own or wrap the chain continuation. Context behavior comes from direct context operations and plan introspection (D15), not a separate hook. |
| `on_input` | Typed event filter | When input is materialized (`ctx.input()`) | Transform/observe spend-once input; matches `input_event` (future input event types). |
| `on_output` | Typed event filter | Per yielded/emitted event | Transform/drop/buffer chunks; registered per event type (`out_event`, `err_event`, ...). Streaming-safe and order-preserving. |
| `on_exit` | Chain lifecycle hook | Once per chain, including error/abort | Cleanup/flush; proposed after descriptor finalizers (fixed in P0.3). |

**`on_sink` is removed.** All invocations are ordinary sequential steps under
`on_tool`; context behavior comes from direct context operations and plan
introspection (D7/D15), not a separate hook or role marking.

```cpp
// Registered once at startup / tool registration (exact API finalized in P1.7)
register_hook<on_tool>(&my_tool_hook);
register_hook<on_input,  input_event>(&my_input_filter);
register_hook<on_output, out_event>(&head_filter);
register_hook<on_output, err_event>(&err_filter);
register_hook<on_exit>(&my_exit_hook);
```

**Typed filter shape** (illustrative; a filter may emit zero or more events):

```cpp
struct head_filter {
    struct state { std::size_t remaining; }; // created per invocation

    void operator()(out_event const& e, state& st, auto&& emit) {
        // transform/drop/buffer; call emit(out_event{...}) for kept chunks
    }
    void finish(state& st, auto&& emit) { /* optional flush */ }
};
```

**`on_tool` shape** (illustrative; exact API finalized in P1.7):

```cpp
struct timing_hook {
    void before(context& ctx) { /* observe/modify before invocation */ }
    void after(context& ctx)  { /* observe after invocation, incl. error */ }
};
```

**Registration/state rules**

- Register with kind, optional match (tool/event type), and a
  per-invocation state factory when stateful. Hooks run in deterministic
  registration order; register them centrally at startup rather than relying on
  cross-translation-unit static initialization order. No numeric priority.
- Ordering semantics: `on_input`/`on_output` run in registration order; for
  `on_tool`, `before` hooks run in registration order and `after` hooks run in
  reverse registration order; `on_exit` runs in registration order unless cleanup
  semantics require LIFO.
- No global mutable filter state; per-run state is created when a matching
  invocation starts, so parallel/forked runs stay isolated.
- Descriptor hooks keep their existing ordering; cross-cutting hooks run at
  execution/input/output/exit boundaries.
- `on_input`/`on_output` use their own emit/feed pipeline, separate from the chain
  cursor.

**No continuation layering:** `on_tool` hooks are pre/post steps around an
invocation, not continuation-wrapping middleware. Only the invocation node calls
`ctx.next*()`; hooks never call `ctx.next*()` to reach an inner layer. The chain is
a linear list advanced by the dispatcher step loop (D3), so there is no per-hook
continuation stack or rebind. P0.6 tests that a hook cannot consume or break the
chain cursor.

### D14. Universal cosmetic flags: `--head` is output-only

**Decision:** universal cosmetic `--head` is **output-only**. It limits
`out_event` output; it never limits stdin, embedded files, restored context, or
accumulated chain context.

- Parsed once before the invocation, stripped from `ctx.args()`, and exposed via
  `ctx.presentation()` / `ctx.head_lines()`.
- Applied by a registration-time `on_output` filter on `out_event` for **every**
  invocation.
- Never applied through `on_input`, and never used to trim input or chain context.
- Diagnostic `err_event` is unaffected unless explicitly decided otherwise.
- Preserve `--head 0` semantics and the `--` / `.exec --` escape.

```text
any invocation
  -> co_yield out_event chunks
  -> on_output head filter
  -> captured output + live writer
```

**Legacy migration note:** current code has inconsistent `--head` uses (sink
chain-input trimming, `note` embedded-input trimming, `stashed` restored-context
trimming). Those are legacy behaviors, not target semantics, and must not be
silently double-parsed. Tools that still need input limiting use a tool-specific
flag (e.g. `--input-head`); there is no target-contract opt-out for input `--head`.
`cli --head` already matches the target output semantics. Tests pin the new
output-only behavior for every migrated tool; the presentation/head filter is
registered at registration time and tools do not mention cosmetic flags.

### D15. Context plan/cursor introspection (no new structs)

**Confirmed:** chain planning already knows each invocation's descriptor and order
(`runtime/chaining.hpp:13-47`, `runtime/chaining.cpp:165-192`), and the dispatcher
owns chain state (`app/prompt/main.cpp:1252-1514`). None of this is exposed to
tools today. There is no barrier/sink role marking in the target (D7).

**Proposed decision:** add flattened read-only accessors directly on `context`; do
**not** introduce `invocation_info`, `barrier_scope`, or similar wrapper structs.
Keep only plan/cursor navigation needed by body-taking nodes like `.each` (D18):

```cpp
// chain neighbors in argv/plan order (not completion order)
tool_descriptor const* previous_tool() const; // nullptr if none
tool_descriptor const* next_tool() const;     // nullptr if none
bool at_end() const;                          // no invocations remain
bool at_body_end() const;                     // current invocation ends its body (.end)
```

`previous_tool()`/`next_tool()` return existing descriptor pointers (name/index
already live there). In legacy parallel batches they describe planned chain order,
not completion order; if completion-order tracking is ever needed, add a separate
accessor rather than overloading these. Body-taking nodes use the body sub-plan/
cursor (D18) to find `.end` and run body invocations one by one; no barrier
accessors exist.

### D16. Agents are ordinary node functions, not an agent framework

**Confirmed:** today an agent is a virtual class returning `task<agent_result>`
through `agent_request` (`agents/agent.hpp:70-126`). `plain`/`plan`/`build`/
`explore` only fill a `loop_spec` (`agents/plain.cpp:20-24`,
`agents/plan.cpp:85-90`, `agents/build.cpp:131-134`,
`agents/explore.cpp:35-40`), and all behavior lives in `run_agent_loop` reading
`agent_config`/`agent_request`/`agent_display` (`agents/loop.cpp:187-471`).
`tools/ai.cpp` parses one shared `loop_cli` and calls
`sync_wait(agent->run(request))` (`tools/ai.cpp:956-1228`). Policy is scattered
across data bags; the agent itself is not visible in its own file.

**Proposed decision:** an agent is an ordinary node function
(`node_task <name>(context& ctx)`, no `.barrier` marking). There is **no** `agent`
class, `agent_spec`, `agent_config`, `agent_request`, `agent_runtime`,
`agent_display`, `agent_result`, `agent_failure`, `loop_spec`, `run_agent_loop`,
or `standard_loop` helper/engine. Policy (flags, explicit toolset, instructions,
permissions, turn loop, chain mapping) is code in the node. Shared mechanics are
awaitable primitives.

| Today | New home |
| --- | --- |
| `agent` virtual class, `create_agent`, `DANA_AGENT` | gone; the node function is the agent |
| `loop_spec` (tools, instructions, permission, granted, single_turn, fallback, policy) | code inside the node |
| `agent_config` (flags parsed once in `tools/ai.cpp`) | node parses its own flags via `parse_agent_flags(ctx.args())` |
| `agent_request` (chain, input, config, aliases, display, session, provider, transport, open_transport) | `context&` + the live `ai::session` the node opened |
| `agent_display` callbacks | `ctx.emit(...)` / `co_yield` typed events |
| `agent_result` | node writes answer to `ctx` (`co_yield`, `ctx.replace_context`, `ctx.published`) |
| `agent_failure` | `tool_error` / `usage_error` |
| `run_agent_loop` monolith | the node's own loop (no `standard_loop`) |
| `effective_toolset` / prompt builders taking `agent_config` | helpers taking explicit args (`tools`, `instructions`, `session`) |
| `session_ops` virtual interface | live `ai::session` + narrow free functions |

**Shared primitives (explicit args, never config bags):**

| Primitive | Replaces / notes |
| --- | --- |
| `co_await ai::open_session(ctx, provider, model)` → `ai::session` | transport open/provider resolve/session resume; picks chat vs API transport from provider info |
| `co_await session.turn(prompt)` → `turn_result` | send path + turn driver; streams prose to `ctx`, saves session, handles context-limit retry/compaction |
| `co_await run_tool_calls(ctx, calls, tools, permission)` → blocks | `tool_batch_runner` + `tool_exec`; call-local context, no outer cursor |
| `parse_agent_flags(ctx.args())` | replaces `parse_loop_args`; returns plain values |
| `prompt::initial(...)`, `prompt::tool_results(...)` | prompt builders with explicit args |
| `permission::ask_writes()`, `permission::read_only()` | existing permission machinery |
| `session.compact()`, `session.save()` | mechanical session ops |

**Layering:** there is no shared loop helper or config type. Each agent node
writes its own turn/tool loop directly over the primitives above; shared code is
limited to the primitives themselves. **Repo/project awareness is out of scope
for now:** no `workspace::detect`, no `project_tools`, no project-derived toolset
selection in this migration. Nodes start from explicit/default toolsets and may
pass an explicit tool list.

**Chat, API, build, plan, `chat.build`:** all are descriptors pointing at nodes.
Provider/transport (chat site vs native API) is chosen inside `ai::open_session`
from provider info; role (build/plan/explore/plain) is the node function; name
(`.ai.gap.build`, `.chat.gap.build`, `.chat.gap.plan`) is a generated descriptor.
If two variants need different loop bodies they are two node functions sharing
primitives; if only transport differs, one node suffices. No class hierarchy.

**Subagent unification:** a call-local context with an exhausted cursor runs the
same agent node; `co_await ctx.next()` returns immediately, and the caller reads
the captured output. One node function serves both the chain step and the
`subagent` tool.

**End-of-chain example (`.note "hello" .ai.gap`):** plan is `[note, ai.gap]`.
`note` yields `"hello"` and appends it to chain context; the dispatcher flushes
and merges at the step boundary. `ai.gap` runs as the next sequential step, reads
`ctx.text()` = `"hello"`, yields its answer, calls `ctx.replace_context(answer)`,
publishes facts, then `co_await ctx.next()`. Because the cursor is past the end,
`next()` returns immediately (defined no-op); the dispatcher still applies the
step boundary (flush/finish output, facts merge, failure policy) before the node
returns and the chain finishes. If a `.save` followed, `next()` would run it with
the answer as `ctx.text()`.

**Rules that keep it honest:**

- No `standard_loop`, loop helper, or config bag; new behavior is code in the
  node.
- The node is the composition root: it opens the session, chooses an explicit
  toolset/instructions/permission, and maps the outcome to chain context.
- No repo/project awareness in the current scope (`workspace::detect`/
  `project_tools` are not part of this migration).
- The primitives are public and sufficient; an agent needs no framework type.
- Chat vs API stays inside `session`; transport-specific turn mechanics live in
  `session.turn`, not in agent nodes.
- Subagent reuses the node via a call-local context.

### D17. Async execution model: single-threaded event loop, no threads by default

**Confirmed:** the blocking boundaries today are libcurl easy `curl_easy_perform`
(`ai/http.cpp:488`, `ai/http.cpp:652-676`), `process::command::run` fork/poll/wait
(`core/process.cpp:162-351`), and `.each`/`.exec` poll loops
(`tools/each.cpp:435-600`, `tools/exec.cpp:132-232`). Parallel chain batches use
`fork()` and require a single-threaded parent (`app/prompt/main.cpp:491-493`).

**Decision:** add a **single-threaded event-loop executor**; do not introduce
worker threads by default. Coroutines suspend on I/O readiness/timers and resume
on the loop.

**Executor modes**

| Mode | Use | Behavior |
| --- | --- | --- |
| `inline_executor` | first slice, unit tests | awaitables complete immediately; no loop |
| `event_loop_executor` | production async | ready queue + `epoll` + timer heap + child-exit notification (pidfd or SIGCHLD self-pipe) + wake pipe for future cross-thread cancellation |

**Async primitives**

| Primitive | Shape | Replaces / notes |
| --- | --- | --- |
| Process spawn | `co_await async::spawn_process(executor, argv, env, stdin)` → `process_handle` | `process::command::run` for async callers; pipes non-blocking, registered with epoll |
| Process streams | `co_await proc.read_stdout()` / `read_stderr()` → chunk/EOF | `.cli` streaming without blocking `on_stdout` callbacks |
| Process wait/kill | `co_await proc.wait()`, `proc.kill(sig)` | `.exec` waiting, timeouts, cancellation; `.each` body runs in-process (D18) |
| Timers | `co_await sleep_for(d)`, `co_await with_timeout(d, task)` | retry backoff, `.exec` and `.each` item timeouts |
| HTTP | `co_await ai::http::perform_async(executor, req)`, `stream_chunks_async(...)` | libcurl **multi** via `CURLMOPT_SOCKETFUNCTION`/`CURLMOPT_TIMERFUNCTION` registered in the loop; retries use timers; cancellation removes the handle |
| File I/O | stays blocking initially | local reads are short; revisit io_uring/offload only with evidence |

```cpp
// .cli target shape: non-blocking child streams
node_task cli(context& ctx) {
    auto proc = co_await async::spawn_process(ctx.executor(), argv);
    while (auto chunk = co_await proc.read_stdout()) {
        co_yield *chunk;                 // out_event; on_output filters apply
    }
    int const code = co_await proc.wait();
    if (code != 0) throw tool_error{...};
    co_await ctx.next();
}

// agent session turn target shape: streaming HTTP
auto reply = co_await session.turn(prompt); // libcurl multi + timers inside
```

**Structured concurrency and cancellation**

- `async::scope`, `when_all`, `when_any` for parallel `.each` items (D18/P3.8),
  concurrent stdout/stderr readers, and future parallel tool calls. Exceptions
  cancel siblings; results stay deterministic; no detached tasks.
- `cancel_source`/`cancel_token` lives in `context`/executor; every async awaitable
  checks it. Process awaitables kill the child, HTTP removes the multi handle,
  timers wake waiters. Blocking calls remain uninterruptible until they return.

**Threads and fork rule**

- No worker threads by default, so existing `fork()` parallel batches remain safe
  and unchanged; forked children run the legacy synchronous path with a fresh/no
  executor and must not inherit loop state.
- Optional `co_await offload(fn)` on a bounded pool only for blocking libraries
  that cannot be made async. If added, fork parallel batches before starting the
  pool and audit every `thread_local`/process-global (D11).
- Blocking tools that are not converted block the loop; acceptable for sequential
  chains. Concurrent scopes must use async primitives or be documented as
  loop-stalling.

**Migration additions:** P3.5 executor seam + timers; P3.6 async process primitives
and `.cli`/`.exec`; P3.7 libcurl multi HTTP + agent streaming/retry; P3.8
structured concurrency/cancellation, parallel `.each` items, and the decision
whether in-process fan-out replaces fork.

### D18. `.each` runs its body in-process

**Confirmed:** current `.each` builds child argv lists, forks/execs the `prompt`
binary per item, polls pipes, enforces per-item timeout, and runs up to `--jobs`
children (`tools/each.cpp:435-600`, `tools/each.cpp:652-860`,
`tools/each.cpp:775-799`). Its body is raw tokens reparsed by the child
(`runtime/chaining.hpp:15-20`, `runtime/chaining.cpp:40-90`,
`runtime/stage.hpp:98-100`); child env carries `PROMPT_INNER*` and
`PROMPT_INNER_ALLOW` grants.

**Decision:** `.each` must not run child `prompt` processes. The parser produces
a **structured body sub-plan** with an explicit `.end` boundary. The `.each` node
owns the item loop in-process:

- For each item, create a per-item context/state (item text as input, or
  `--stdin` item text) and run the body invocations one by one through the body
  cursor until the `.end` boundary. The node can inspect the plan ahead
  (`next_tool()`, `at_body_end()`, body cursor) to find `.end` easily.
- No fork/exec, no `PROMPT_INNER*`, no `PROMPT_INNER_ALLOW`; permissions/policy
  inherit from the parent context.
- Item substitution (`{field}`, `{file}`) happens in-process on body args before
  invocation; reserved-token rejection stays.
- Preserve `--list`, `--limit`, `--print`, `--json`, `--on-item-error`,
  `--keep-files`, `{file}`, item headers, and nested `.each` (nested body plans;
  keep a depth guard if desired).
- `--jobs` runs items sequentially in-process first; parallel items use
  `async::scope`/`when_all` in P3.8 (D17). `--timeout` uses timers/cancellation.

```cpp
// tools/each.cpp — target shape (illustrative)
node_task node(context& ctx) {
    auto const opts = parse_each_args(ctx.args());
    auto const body = ctx.body_plan(); // structured invocations ending at .end
    // ... extract items from ctx.text(), apply --limit/--list/--print ...

    for (std::size_t i = 0; i < total; ++i) {
        auto item = ctx.item_context(item_text(items[i]), opts.stdin_item);
        while (!item.at_body_end()) {
            co_await item.next(); // run next body invocation in-process until .end
        }
        // ... collect item out/err/status, apply --on-item-error/--json ...
    }
    co_yield merged_output;
    co_await ctx.next();
}
```

### Target tool examples (illustrative end state)

These snippets show how different tool types are expected to look after the
migration. They are **illustrative**: the exact `context` accessor spelling is
finalized in P1.2, and legacy tools remain behind the adapter until their own
migration TODO. Every node has the signature `node_task node(context& ctx)` (where
`using node_task = co_task<void>;`) and advances through the chain cursor via
`co_await ctx.next()` or `ctx.next_all()` (D3). All
`context` fields are private, so the examples use accessors/mutators.

#### 1. Pure normal tool (`note`)

No process or network work; reads `ctx.args()`/`ctx.input()`, yields the result,
then continues. This is the first-slice normal tool (`tools/note.cpp:9-80`).
`--head` is a universal output-only cosmetic flag handled by the registration-time
`on_output` filter (D14); `note` does not parse it or use it on input.

```cpp
// tools/note.cpp — target shape
node_task node(context& ctx) {
    bool                          prepend = false;
    std::vector<std::string_view> notes;

    auto const args = ctx.args(); // --head already stripped (D14)
    for (std::size_t i = 0; i < args.size(); ++i) {
        if (args[i] == "--prepend" || args[i] == "-p") {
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
        if (ctx.input()->available()) {
            output += embed_stdin(ctx.input()->text());
        }
    } else {
        if (ctx.input()->available()) {
            output += embed_stdin(ctx.input()->text());
        }
        if (!notes.empty()) {
            output += '\n';
        }
        for (auto note : notes) {
            output += std::string(note) + "\n\n";
        }
    }

    co_yield output;     // out_event; executor captures + streams
    co_await ctx.next(); // advance to next step; dispatcher flushes before later nodes see ctx.out()
}
```

#### 2. Streaming/process normal tool (`cli`)

Target shape uses the async process primitives (D17, P3.6) so each chunk is
awaitable and `co_yield` streams it. Until that refactor exists, callback-based
tools use the `ctx.emit(chunk)` bridge to the same pipeline
(`tools/cli.cpp:116-170`, `runtime/stage.cpp:10-33`).

```cpp
// tools/cli.cpp — target shape (async process streams, D17)
node_task node(context& ctx) {
    auto cmd_args = positional_args(ctx);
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
    auto proc = co_await async::spawn_process(ctx.executor(), argv);
    co_await proc.write_stdin(ctx.input()->text());
    proc.timeout(kCliTimeout);

    while (auto chunk = co_await proc.read_stdout()) {
        co_yield *chunk; // out_event; on_output filters (e.g. --head) apply
    }

    int const code = co_await proc.wait();
    if (code != 0) {
        auto status = std::format("(Exited with status: {})\n", code);
        co_yield status; // keep temporary alive until executor resumes
    }

    co_await ctx.next();
}
```

#### 3. Context-clearing tool (`clear`)

Context-clearing tools use direct `context` operations; the dispatcher still owns
the step boundary, failure policy, facts merge, and flush
(`tools/clear.cpp:11-50`, `app/prompt/main.cpp:1443-1514`). This is the
first-slice context-clearing tool. No barrier/sink marking is used.

```cpp
// tools/clear.cpp — target shape
node_task node(context& ctx) {
    if (!ctx.args().empty()) [[unlikely]] {
        throw usage_error{"prompt clear: does not take arguments\n" + help_text(render_help_clear)};
    }

    ctx.set_no_clipboard(true);
    ctx.clear();         // directly clear accumulated chain context; not ctx.out()/emitted output
    co_await ctx.next(); // dispatcher applies failure policy/facts/flush before next step
}
```

Registration is an ordinary node descriptor (no `.barrier`/`.accepts_context_flags`):

```cpp
DANA_TOOL({
  .name          = "clear",
  .summary       = "Reset the accumulated chain context for later prompts and tools.",
  .step_fn       = &node,
  .stream_output = false,
  .category      = dana::tool_category::core,
});
```

#### 4. Body-taking node (`.each`)

The body is a structured sub-plan with an explicit `.end` boundary; items run
in-process through the body cursor, with no child `prompt` processes (D18). Item
parallelism via `--jobs` is sequential first and coroutine fan-out later (P3.8).

```cpp
// tools/each.cpp — target shape (in-process body sub-plan/cursor, D18)
node_task node(context& ctx) {
    auto const opts = parse_each_args(ctx.args());
    if (ctx.body_plan().empty() && !opts.list) {
        throw usage_error{"prompt each: a body is required (end it with .end)\n" +
                          help_text(render_help_each)};
    }

    // ctx.text() is the accumulated chain context.
    auto const matches = extract::run(ctx.text(), *sel);
    auto       items   = extract::items_to_json(matches, false);
    // ... apply --limit/--list/--print, build item texts/files ...

    for (std::size_t i = 0; i < total; ++i) {
        // Per-item context/state; item substitution happens in-process.
        auto item = ctx.item_context(item_text(items[i]), opts.stdin_item);
        while (!item.at_body_end()) {
            co_await item.next(); // runs next body invocation until .end
        }
        // ... collect item out/err/status, apply --on-item-error/--json ...
    }

    co_yield merged_output;
    co_await ctx.next();
}
```

#### 5. Remote/tool-call tool (`subagent`)

`subagent` has two faces today: a chain placeholder (`execute_subagent_prompt`)
and a JSON tool-call executor (`remote_exec_fn = execute_subagent`)
(`tools/subagent.cpp:77-157`). In the target model, the chain face is an ordinary
node; the tool-call face can remain wrapped by `execute_tool` during Phase 1 and
become a tool-call node in Phase 2 (P2.2).

```cpp
// tools/subagent.cpp — chain face (target shape)
node_task node(context& ctx) {
    co_yield "subagent is a tool: pass a JSON `agent` and `prompt` through the tool-call interface.\n";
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

#### 6. Agent node functions (`.ai.*`, `.chat.*`, `chat.build`, ...)

Agents are ordinary node functions (D16). Each node owns its flags, explicit
toolset, instructions, permission, session, and chain mapping, and writes its own
loop over the shared primitives. There is no `standard_loop` helper and no
repo/project awareness.

**`build` (own turn/tool loop):**

```cpp
// agents/build.cpp — target shape
node_task build(context& ctx) {
    auto opts    = parse_agent_flags(ctx.args());
    auto session = co_await ai::open_session(ctx, opts.provider, opts.model);
    auto tools   = agents::default_tools(access::all);
    auto perm    = permission::ask_writes();

    if (opts.print_prompt) {
        auto prompt = prompt::initial(ctx, session, tools, build_instructions());
        co_yield prompt;
        ctx.replace_context(prompt);
        co_await ctx.next();
        co_return;
    }

    auto prompt = prompt::initial(ctx, session, tools, build_instructions());
    std::string answer;
    int         turns     = 0;
    bool        exhausted = false;
    while (true) {
        auto reply = co_await session.turn(prompt);
        if (reply.tool_calls.empty()) {
            answer = reply.answer;
            break;
        }
        if (opts.max_turns != 0 && ++turns >= opts.max_turns) {
            exhausted = true;
            answer    = reply.answer;
            break;
        }
        auto blocks = co_await run_tool_calls(ctx, reply.tool_calls, tools, perm);
        prompt      = prompt::tool_results(reply, blocks);
    }
    if (exhausted) {
        ctx.emit(err_event{"! stopped after " + std::to_string(turns) +
                           " turns while the model was still calling tools\n"});
    }

    answer = session.reveal(opts.transcript ? session.transcript() : answer);
    co_yield answer;
    ctx.replace_context(answer);
    ctx.published().set(fact_keys::ai_provider, opts.provider);
    ctx.published().set(fact_keys::agent, "build");
    if (!answer.empty()) {
        ctx.published().set(fact_keys::ai_answer, answer);
    }
    co_await ctx.next();
}
```

**`plan` (same explicit loop with read-only tools/permission/instructions):**

```cpp
// agents/plan.cpp — target shape
node_task plan(context& ctx) {
    auto opts    = parse_agent_flags(ctx.args());
    auto session = co_await ai::open_session(ctx, opts.provider, opts.model);
    auto tools   = agents::default_tools(read_only_access(access::question | access::todo));
    auto perm    = permission::read_only();

    // Same while-loop as build, with plan_instructions() and read-only tools/perm.
    std::string answer;
    auto prompt = prompt::initial(ctx, session, tools, plan_instructions());
    while (true) {
        auto reply = co_await session.turn(prompt);
        if (reply.tool_calls.empty()) {
            answer = reply.answer;
            break;
        }
        auto blocks = co_await run_tool_calls(ctx, reply.tool_calls, tools, perm);
        prompt      = prompt::tool_results(reply, blocks);
    }

    answer = session.reveal(answer);
    co_yield answer;
    ctx.replace_context(answer);
    ctx.published().set(fact_keys::agent, "plan");
    co_await ctx.next();
}
```

**`plain` (one turn, no loop):**

```cpp
// agents/plain.cpp — target shape
node_task plain(context& ctx) {
    auto opts    = parse_agent_flags(ctx.args());
    auto session = co_await ai::open_session(ctx, opts.provider, opts.model);
    auto reply   = co_await session.turn(ctx.text());
    co_yield reply.answer;
    ctx.replace_context(reply.answer);
    co_await ctx.next();
}
```

**Custom agent writing its own loop (two-phase, explicit toolsets):**

```cpp
// agents/refactor.cpp — target shape; own loop, no standard_loop
node_task refactor(context& ctx) {
    auto opts    = parse_agent_flags(ctx.args());
    auto session = co_await ai::open_session(ctx, opts.provider, opts.model);

    // Phase 1: read-only exploration
    auto read_tools = agents::default_tools(read_only_access());
    auto prompt = prompt::initial(ctx, session, read_tools, refactor_scan_instructions());
    auto reply  = co_await session.turn(prompt);
    auto blocks = co_await run_tool_calls(ctx, reply.tool_calls, read_tools,
                                          permission::read_only());
    // ... continue phase-1 turns as needed ...

    // Phase 2: switch to explicit write tools and continue with own loop
    auto write_tools = agents::default_tools(access::all);
    auto perm        = permission::ask_writes();
    auto next_prompt = prompt::tool_results(reply, blocks);
    while (true) {
        auto r = co_await session.turn(next_prompt);
        if (r.tool_calls.empty()) {
            co_yield r.answer;
            ctx.replace_context(r.answer);
            break;
        }
        auto b       = co_await run_tool_calls(ctx, r.tool_calls, write_tools, perm);
        next_prompt  = prompt::tool_results(r, b);
    }
    co_await ctx.next();
}
```

**`subagent` reuses the same agent node via a call-local context:**

```cpp
// tools/subagent.cpp — tool-call face (target shape)
co_task<tool_result> subagent_call(tool_call::call const& call, context& ctx) {
    auto child = call_local_context(ctx, call.input);      // exhausted chain cursor
    co_await invoke_node(resolve_agent_node(call.agent), child); // same agent node
    co_return tool_result::ok(child.out());
}
```

**Registration is an ordinary node descriptor:**

```cpp
DANA_TOOL({
  .name          = "ai.gap.build",
  .summary       = "Run the build agent with the gap provider.",
  .step_fn       = &build,
  .stream_output = true,
  .category      = dana::tool_category::ai,
});
```

**End-of-chain trace (`.note "hello" .ai.gap`):** plan is `[note, ai.gap]`.
`note` yields `"hello"` and appends it to chain context; the dispatcher flushes
and merges at the step boundary. `ai.gap` runs as the next sequential step, reads
`ctx.text()` = `"hello"`, yields its answer, `ctx.replace_context(answer)`,
publishes facts, then `co_await ctx.next()`. Because the cursor is past the end,
`next()` returns immediately (defined no-op); the dispatcher still applies the
step boundary (flush/finish output, facts merge, failure policy) before the node
returns and the chain finishes. If a `.save` followed, `next()` would run it with
the answer as `ctx.text()`.

**What disappears:** `agent` virtual class, `create_agent`, `DANA_AGENT`,
`agent_info`, `agent_config`, `agent_request`, `agent_display`, `agent_result`,
`agent_failure`, `loop_spec`, `run_agent_loop`, `standard_loop`, `loop_outcome`,
`standard_turn_policy`, `session_ops`, `workspace::detect`, `project_tools`,
`sync_wait` loop plumbing in `tools/ai.cpp`, and the per-agent classes in
`plain.cpp`/`plan.cpp`/`build.cpp`/`explore.cpp`.

**Example takeaway:** all tool types converge on one `node_task node(context&)`
shape (where `using node_task = co_task<void>;`), but the migration order is
deliberately uneven: simple tools first, streaming/process/body/agent tools
later, and tool-call pipeline composition after the adapter is proven.

---

## 5. Prioritized TODO lists

Each TODO lists: **Action**, **Why**, **Files/symbols**, **Depends on**,
**Acceptance criteria**, **Risk**, **Type**.

### Phase 0 — Baseline, inventory, and design spikes

#### P0.1 Characterization tests for current chain/sink behavior
- **Action:** Add tests that pin normal batch ordering, parallel outcome order,
  sequential/filter ordering, spend-once input, sink failure policies
  (`abort`/`continue`/`skip`), `--with-context`, legacy `--head` input trimming
  (target is output-only, D14), `--show-context`,
  restore/clear/passthrough, facts merge order, finalizer timing, streaming
  output order, and current `.each` child-process behavior (baseline before D18).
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

#### P0.2 Inventory every descriptor, hook, capability, and nested execution path
- **Action:** Produce a table of all `DANA_TOOL` registrations with current
  `role` (target: removed; no barrier/sink marking), `stream_output`, `keeps_stdin`,
  `takes_body`, `files`, `sequential`, `preflight`/`declare`/`finalize`,
  guard/after hooks, `remote_exec_fn`, whether execution blocks on
  process/network/agent work, and which tools take a body (`.each`).
- **Why:** The adapter must cover all descriptor shapes; hidden hooks are the main
  source of migration surprises.
- **Files/symbols:** `runtime/tool_registry.hpp:125-222`, `tools/*.cpp`,
  `agents/*.cpp`, `mcp/*.cpp`; use `rg "DANA_TOOL|DANA_AGENT"` as input.
- **Depends on:** none.
- **Acceptance criteria:** Inventory covers every registered tool/sink and marks
  the first-slice candidates; no descriptor field is unclassified.
- **Risk:** Low.
- **Type:** Design/Inventory.

#### P0.3 Write and approve the design decisions D1–D18
- **Action:** Review the decisions above, especially task ownership, chain cursor
  range operations (`next()`/`next_all()`) and step-boundary semantics, merged
  `context` shape, direct context operations (`ctx.clear()`), removal of
  `chain_role::sink`/barrier marking with sequential execution as the default,
  hook registration/pipeline behavior, universal cosmetic flags, plan/cursor
  introspection, agents as ordinary node functions with node-owned loops (no agent
  class/spec/config/runtime/`standard_loop`/repo awareness), in-process `.each`
  body execution (D18), async executor model (D17), error mapping, and keeping the
  legacy fork boundary during migration. Record accepted choices in this skill or
  a design note.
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
  `context` lifetime (including merged read/write fields), and cursor
  monotonicity/past-end behavior.
- **Why:** `agents::task<T>` is minimal and has no scheduler/cancellation; reference
  coroutine parameters are a known hazard (`agents/task.hpp:193-199` has lint
  suppressions for reference parameters). The new design must not inherit
  dangling-reference risks.
- **Files/symbols:** `agents/task.hpp:30-57`, `agents/task.hpp:107-157`,
  `agents/task.hpp:205-217`; new test under `tests/unit/`.
- **Depends on:** P0.3.
- **Acceptance criteria:** Tests pass under Debug ASan; a node can short-circuit
  without calling any `next*` operation; repeated `next*` calls advance
  monotonically and past-end behavior is defined and tested; exceptions map to the
  expected outcome without leaks.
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

#### P0.6 Step-boundary and typed `co_yield`/streaming-filter spike
- **Action:** Build a small spike proving the linear chain cursor (`ctx.next()`,
  `ctx.next_all()` return through the dispatcher step loop) with
  an `on_tool` pre/post hook plus typed
  `co_yield` output and a stateful typed `on_output` filter: the tool calls
  `co_await ctx.next()`, streaming chunks pass through a head limiter without full
  buffering, `err_event` routes to its own bucket, and typed `on_input` transforms
  spend-once input once. Verify the dispatcher flushes output and applies
  step-boundary/facts before advancing, hooks do not consume the chain cursor,
  exceptions/short-circuit, chunk lifetime, and per-invocation filter state
  isolation.
- **Why:** Step-boundary ordering, monotonic cursor range semantics, `co_yield`
  suspension, and streaming filters are the main new lifetime/ordering hazards
  introduced by D3/D6/D13–D14.
- **Files/symbols:** `agents/task.hpp:30-57`, `runtime/stage.cpp:10-33`,
  `runtime/stage.hpp:32-45`; new test under `tests/unit/`.
- **Depends on:** P0.3, P0.4.
- **Acceptance criteria:** Spike passes under Debug ASan; `next()` runs one step,
  `next_all()` runs the remainder; hooks
  cannot consume or break the cursor; dispatcher flushes
  output and applies step-boundary/facts before the next step; `co_yield`/`ctx.emit`
  chunks preserve order and limit both captured and streamed output;
  `out_event`/`err_event` routing is correct; yielded temporary lifetime is safe;
  per-invocation state does not leak between runs.
- **Risk:** High (step-boundary/streaming).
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

#### P1.2 Define merged `context`, chain cursor, and node adapter
- **Action:** Define the per-invocation `context` that merges the old `view` read
  fields, `result` write fields, and the private borrowed chain cursor (all
  private, exposed via accessors including `ctx.next()`,
  `ctx.next_all()`); keep borrowed
  chain/environment/input state read-only; expose direct chain-context operations
  (`ctx.clear()`, `ctx.replace_context()`, `ctx.append_context()`, `ctx.restore()`)
  rather than deferred clear flags; expose typed events (`out_event`,
  `err_event`, `input_event`, `output_event` variant, `out()`/`err()` shortcuts),
  captured `out()`/`err()` accessors, and callback bridge
  `emit(out_event{...})`/`emit(chunk)`; implement an adapter that can invoke
  either a `node_task node(context&)` middleware node or an existing `exec_fn`
  (mapping legacy `view`/`result` to/from `context` without duplicating state).
- **Why:** This is the core seam for `node_task node(context&)` without rewriting
  all tools or creating a chain-wide god-object.
- **Files/symbols:** `runtime/stage.hpp:82-155`, `runtime/tool_registry.hpp:72-78`,
  `runtime/tool_registry.hpp:125-148`, `app/prompt/main.cpp:303-346`,
  `runtime/stage.cpp:57-124`.
- **Depends on:** P1.1, P0.3.
- **Acceptance criteria:** Existing tools run unchanged through the adapter; a
  test node receives the expected merged read/write fields; `next()` and
  `next_all()` advance monotonically through the dispatcher
  boundary; no
  chain-state/history/policy/session state is added to `context`; legacy
  `view`/`result` are not duplicated as divergent copies.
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
  `run_sub_tool_text` paths; errors/streaming/input flags match the `exec_fn` path.
- **Risk:** Medium.
- **Type:** Refactor/Migration.

#### P1.4 Migrate `note` (normal tool) to middleware
- **Action:** Port `execute_note` to the middleware signature using the adapter,
  preserving argument parsing, input embedding, `--prepend`, and help. Remove
  `note`'s legacy `--head` input parsing; `--head` is output-only and stripped
  before `ctx.args()` (D14).
- **Why:** `note` is a simple, pure normal tool with input interaction and no
  process/network dependency (`tools/note.cpp:9-80`), ideal for proving the seam.
- **Files/symbols:** `tools/note.cpp:9-80`, `runtime/tool_registry.hpp:125-148`,
  `app/prompt/main.cpp:303-346`.
- **Depends on:** P1.3.
- **Acceptance criteria:** `prompt note ...`, piped input, `--head` output-only,
  `--prepend`, help, history, and no-sink/sink chains match baseline (except the
  intentional `--head` input→output change); new unit test invokes the
  middleware directly.
- **Risk:** Low.
- **Type:** Migration/Test.

#### P1.5 Migrate `clear` (context-clearing tool) through middleware while keeping step boundary in dispatcher
- **Action:** Port `execute_clear` to the middleware signature using direct
  `ctx.clear()` (clears accumulated chain context, not `ctx.out()`/emitted output);
  keep failure policy/facts/flush in the dispatcher. Context mutations are
  immediate and non-transactional (D7): validate arguments before `ctx.clear()`.
  Do not add a barrier/sink marker; compatibility maps legacy `chain_role::sink`
  behavior in the dispatcher during transition.
- **Why:** Proves direct context mutation and dispatcher-owned step-boundary
  ownership without moving policy into tools (`tools/clear.cpp:11-50`,
  `app/prompt/main.cpp:1443-1514`).
- **Files/symbols:** `tools/clear.cpp:11-50`, `app/prompt/main.cpp:1413-1514`,
  `runtime/sink.cpp:43-102`, `runtime/tool_registry.hpp:125-148`.
- **Depends on:** P1.4.
- **Acceptance criteria:** `.clear` still clears text/facts/redaction/incomplete and
  preserves already-emitted output/clipboard; invalid arguments fail before any
  mutation; shared context flags and `--on-error` behavior unchanged; integration
  `test_clear.sh` passes.
- **Risk:** Medium (context interactions).
- **Type:** Migration/Test.

### First-slice concrete implementation spec (P1.1–P1.5)

This section records the exact current contracts and the concrete file/API plan
for the first slice so implementation can resume after compaction without
re-reading the tree.

**Confirmed current contracts**

- `runtime/stage.hpp:84-120` `view`: public aggregate fields `name`, `args`
  (`text::string_views`), `text`, `index`, `body`, `prior_` (`facts const*`),
  `env_` (`environment const*`), `in_` (`stdin_source*`), `chain`
  (`chain_state const*`), `head` (`std::optional<std::size_t>`), `granted`,
  `api_mode`. Free helpers `prior_of`, `env_of`, `in_of`, `access_of`.
- `runtime/stage.hpp:124-155` `result`: public fields `out`, `err`,
  `stderr_buffer`, `published`, `no_clipboard`, `clear`, `restore`,
  `restore_append`, `silent`, `folded`, `stdout_streamed`, `stderr_streamed`,
  `stream` (`stream_config`); methods `write_stdout(chunk)` (append + optional
  live tee + set `stdout_streamed`), `write_stderr(chunk)` (append to
  `stderr_buffer` + optional live tee), `finish_streams()`.
- `runtime/chain_state.hpp:15-24`: `chain_state{text, known, redacted,
  incomplete}`; `append(chain_state&, block, redacted)` and `clear(chain_state&)`
  in `runtime/chain_state.cpp`.
- `runtime/tool_registry.hpp:75`: `using exec_fn = void (*)(view const&, result&);`
  `tool_descriptor` has `execute_fn`, `render_help_fn`, `role`, hooks, flags,
  `category`, `required`. `register_tool` (`runtime/tool_registry.cpp:161-164`)
  currently aborts unless `name` non-empty and `execute_fn != nullptr`.
- Only two production call sites invoke `execute_fn`:
  `app/prompt/main.cpp:309` (`run_prompt`) and `runtime/stage.cpp:113`
  (`run_sub_tool_text`).
- `run_prompt` (`app/prompt/main.cpp:303-346`): constructs `result`, moves
  `stream_config` into it, calls `execute_fn`, `finish_streams()`, sanitizes
  `out`, copies fields into `segment_outcome`, catches `tool_error` preserving
  partial output/error/exit code, sets `stdin_consumed = in_of(input).piped()`.
- `run_sub_tool_text` (`runtime/stage.cpp:67-124`): resolves descriptor, checks
  capability, merges prior facts, creates child `stdin_source`, builds child
  `view`, calls `execute_fn`, maps `tool_error` with `in.spent()`.
- `agents/task.hpp`: namespace `dana::agents`, lazy move-only `task<T>` with
  `task<void>` specialization, `sync_wait`; used by `agents/plan.cpp`,
  `agents/build.cpp`, `agents/explore.cpp`, `agents/agent.hpp`, `tools/ai.cpp`,
  `tests/unit/test_agents.cpp`.
- `tools/note.cpp:9-80`: parses `--head N` (validates missing value only),
  `--prepend`/`-p`, other args as notes; reads `in_of(v).piped()/text()`; uses
  `embed_stdin(text, head_lines)` (note: `embed.cpp:379-381` ignores
  `head_lines`); sets `r.out`; help mentions `--head` as embedded-context trim.
- `tools/clear.cpp:11-50`: rejects any args with
  `usage_error{"prompt clear: does not take arguments\n" + help_text(...)}`;
  sets `r.no_clipboard = true; r.clear = true`; registered `.role =
  chain_role::sink`, `.stream_output = false`.
- Sink path in `app/prompt/main.cpp`: `run_sink` (`:1413-1430`) builds view with
  `in_view.chain = &state` and calls `run_prompt`; `update_from_sink`
  (`:1443-1514`) interprets `outcome.clear` by calling `clear(state)` and records
  merge `"clear"`. `run_sink` is the only place that has mutable `state`.
- `tests/CMakeLists.txt` globs `tests/unit/test_*.cpp`; only 11 integration
  scripts are registered with `add_test` (`ai_native`, `mcp`, `acp`, `tse_cache`,
  `lsp`, `skill`, `commit_apply`, `file_filter`, `file_framing`,
  `change_filters`, `exec_help`, `yt`, `cpp_core`, `catalog`). Other scripts such
  as `test_clear.sh`/`test_output.sh`/`test_save.sh` must be run manually against
  `build-debug/prompt` (or via a new `add_test` if desired).

**P1.1 `runtime/co_task.hpp`**

- Move `agents/task.hpp` logic to `dana::co_task<T>` in
  `runtime/co_task.hpp` (header-only). Keep `detail::co_task_promise<T>` and
  `co_task_promise<void>` with lazy `initial_suspend`, one stored value/exception,
  continuation resume in `final_suspend`, move-only handle ownership, exception
  rethrow in `await_resume`.
- Add `template <class T> using node_task = co_task<void>;` directly in `dana`.
- Add `dana::sync_wait(co_task<T>)`; keep `dana::agents::sync_wait` via
  `using dana::sync_wait;`.
- `agents/task.hpp` becomes a compatibility shim:
  `template <class T> using task = dana::co_task<T>;` plus
  `using dana::sync_wait;` in `dana::agents`.
- Add typed yield support to `co_task_promise<void>` (and driver accessors on
  `co_task<T>`): include `runtime/events.hpp`; store
  `std::optional<output_event> yielded`; `yield_value(std::string_view)` ->
  `out_event`, `yield_value(out_event)`, `yield_value(err_event)` return
  `std::suspend_always`; expose `bool done()`, `void resume()`,
  `std::optional<output_event> take_yielded()` (void-only via `if constexpr`).
  No scheduler, no threads. Chunk lifetime rule: yielded `string_view` must stay
  valid until the coroutine resumes (named locals in frame are safe; callers
  should not pass dangling temporaries).

**P1.2 `runtime/events.hpp`, `runtime/context.hpp`, `runtime/context.cpp`**

- `runtime/events.hpp`: `struct out_event{std::string_view text;};`,
  `struct err_event{...};`, `struct input_event{...};`,
  `using output_event = std::variant<out_event, err_event>;`,
  `inline out_event out(std::string_view)`, `inline err_event err(...)`.
- `context` is a class with **all fields private**. During transition it wraps
  the existing per-invocation `view const*` and `result*` (one source of truth;
  no duplicated state) plus optional `chain_state*` and `chain_cursor*`:
  - Read accessors: `name()`, `args()`, `text()`, `index()`, `body()`,
    `prior()`, `env()`, `input()` (`stdin_source&`), `chain()`, `head()`,
    `granted()`, `api_mode()`.
  - Captured output: `out()` (`result.out`), `err()` (`result.stderr_buffer`),
    `diagnostic_buffer()` (`result.err`), `out_streamed()`, `err_streamed()`,
    `stream()`.
  - Result mutators: `published()` (`facts&`), `no_clipboard()`/
    `set_no_clipboard()`, `silent()`/`set_silent()`, `folded()`/`set_folded()`.
  - Typed output: `emit(output_event)`, `emit(out_event)`, `emit(err_event)`,
    `emit(std::string_view)` (out shorthand). `out_event` appends via
    `result::write_stdout` (captured + optional live tee); `err_event` via
    `result::write_stderr`. No `co_yield` driver requirement for note/clear in
    the slice, but the adapter drives yielded events identically.
  - Presentation: parse `--head N`/`--head=N` from `view.args` in the context
    constructor for **middleware nodes only** (legacy `exec_fn` tools keep their
    own parsing until P2.9). Stop at `--` and keep it in `args()`. Validation:
    missing value -> `usage_error{"Missing value for --head\n"}`; bad value ->
    `usage_error{"--head requires a non-negative integer\n"}`. Store stripped
    args in context-owned `std::vector<std::string_view>`; `args()` returns that
    span/view. `head_lines()`/`presentation()` expose the parsed value. Apply a
    streaming-safe head limiter to `out_event` before `write_stdout` (first N
    lines including newline; N=0 drops all; no trailing-newline partial line is
    kept when under limit). `--head` never trims input.
  - Direct chain-context operations (immediate, non-transactional; no dispatcher
    snapshot/rollback): `clear()` calls `dana::clear(*chain)` when chain is
    non-null and also sets `result.clear = true` so the legacy dispatcher still
    records merge `"clear"`/preserves policy; `replace_context(text)` sets
    `chain.text` to stripped text + newline (nonempty), resets `redacted`;
    `append_context(text, redacted=false)` calls `dana::append`;
    `restore(chain_state const&)` assigns `*chain`; `suppress_output()` sets
    `result.silent = true`. Tools must validate/do fallible work before mutating.
  - Continuation: `chain_cursor` struct (borrowed, dispatcher-owned) holds
    optional plan span `std::span<tool_descriptor const* const> plan`, `index`
    (next unexecuted), `end`, `run_step` callback
    `std::function<void(std::size_t)>`, and `advance(std::size_t count)` that
    loops while `count-- > 0 && index < end`, takes `i = index++`, calls
    `run_step(i)`. `ctx.next()` returns an inline awaitable (ready immediately)
    that calls `advance(1)`; `ctx.next_all()` calls `advance(end - index)`.
    Past-end is a defined no-op. `at_end()` means no remaining invocations;
    `previous_tool()`/`next_tool()` use `view.index` + plan span; `at_body_end()`
    returns false until D18 body sub-plans exist. No `next_sink()`.
  - `invocation_options { chain_state* chain = nullptr; chain_cursor* cursor =
    nullptr; }` passed by callers that can supply mutable chain state/cursor.
- `runtime/context.cpp` implements non-inline methods (presentation parse, emit
  head filter, chain ops, cursor advance).

**P1.3 Adapter and descriptor**

- `runtime/tool_registry.hpp`: forward declare `context`; add
  `using node_fn = node_task (*)(context&);` and descriptor field
  `node_fn step_fn = nullptr;` (place after `render_help_fn` so existing
  designated initializers remain valid). `register_tool` requires non-empty name
  and `(execute_fn != nullptr || step_fn != nullptr)`. Keep `execute_fn` for all
  unmigrated tools; migrated tools may set only `step_fn`.
- New `runtime/invoke.hpp/.cpp`:
  `void invoke_tool(tool_descriptor const& desc, view const& input, result& out,
  invocation_options options = {});`
  - If `desc.step_fn != nullptr`: construct `context(input, out, options)`, call
    `node_task task = desc.step_fn(ctx)`, drive it inline: `task.resume()` until
    done; whenever `task.take_yielded()` has an event, `ctx.emit(event)` then
    resume; after done call `task.await_resume()` (or equivalent) to rethrow
    captured exceptions. Never swallow exceptions; let `tool_error` propagate.
  - Else if `desc.execute_fn != nullptr`: call `desc.execute_fn(input, out)`.
  - Else throw `tool_error`/abort impossible after registry validation.
- `app/prompt/main.cpp`: `run_prompt` gains optional
  `dana::invocation_options options = {}` parameter (default keeps existing call
  sites compiling) and replaces `desc.execute_fn(input, out)` with
  `dana::invoke_tool(desc, input, out, options)`; `run_sink` passes
  `{.chain = &state}`. `runtime/stage.cpp` `run_sub_tool_text` replaces
  `desc->execute_fn(child, out)` with `dana::invoke_tool(*desc, child, out)`.
  This is the single invocation helper for P1.3; P2.1 later consolidates further.

**P1.4 `note` migration**

- Replace `execute_note` with `node_task note(context& ctx)`:
  - `ctx.args()` already has `--head` stripped; parse `--prepend`/`-p` and
    collect remaining args as notes (including `--` if present, matching old
    behavior).
  - Read `ctx.input().piped()`/`text()`; preserve `embed_stdin` calls and
    `--prepend` ordering exactly.
  - Emit final output via `ctx.emit(output)` (or `out_event{output}`); `--head`
    is now applied by the context output filter (output-only).
  - Update help text to describe `--head N` as keeping the first N output lines
    (and keep `--prepend`/`-p`).
  - Register `.step_fn = &note` and keep `.render_help_fn`,
    `.category = core`; remove `.execute_fn`. Keep `.stream_output` default.

**P1.5 `clear` migration**

- Replace `execute_clear` with `node_task clear(context& ctx)`:
  validate `ctx.args().empty()` first (same `usage_error` message/help), then
  `ctx.set_no_clipboard(true); ctx.clear(); co_await ctx.next();`. `ctx.clear()`
  clears accumulated chain context immediately (and sets legacy `result.clear`
  for merge label); no snapshot/rollback. Register `.step_fn = &clear`, keep
  `.role = chain_role::sink` and `.stream_output = false` during transition
  (sink role removal is later work), remove `.execute_fn`.
- `run_sink` must pass `{.chain = &state}` to `run_prompt` so `ctx.clear()`
  reaches the live chain state. Existing `update_from_sink` still handles
  `outcome.clear` idempotently.

**First-slice implementation status (done)**

Implemented: `runtime/events.hpp`, `runtime/co_task.hpp` (with
`node_task`/typed `co_yield`/manual `sync_wait`), `agents/task.hpp` shim,
`runtime/context.hpp/.cpp`, `runtime/invoke.hpp/.cpp`,
`tool_descriptor::step_fn` + registry validation, `run_prompt`/`run_sink`/
`run_sub_tool_text` routing through `invoke_tool`, `tools/note.cpp` and
`tools/clear.cpp` migrated to `step_fn`, and unit tests `test_task.cpp` /
`test_context.cpp`. Debug build is warning-free; `ctest` passes all tests
except the pre-existing `test_ai` renderer ANSI-color failure (unrelated to
this slice). Integration checks `test_clear.sh`, `test_output.sh`,
`test_stash.sh` pass; `test_save.sh` reaches its `.tse --days 0` offline
check which currently aborts in pre-existing tse code on a network 502.
Next slice: P2.1+ as planned below.

**First-slice tests and verification**

- New `tests/unit/test_task.cpp`: lazy start, move-only, exception rethrow,
  nested `co_await`, `node_task`/`co_task<void>` compile and `sync_wait` for
  `co_task<T>`; ASan clean.
- New `tests/unit/test_context.cpp`: middleware node receives expected merged
  fields; `emit` routes out/err and streams; `--head` stripped from args and
  filters output only; `next()`/`next_all()` monotonic, repeatable, past-end
  no-op using a test cursor runner; adapter parity between `step_fn` and
  `execute_fn`; direct `ctx.clear()`/`replace_context()`/`append_context()`/
  `restore()` semantics; note middleware behavior and direct invocation.
- New `tests/unit/test_invoke.cpp` or extend context test: descriptor with
  `step_fn` executes through both top-level `run_prompt`-equivalent and
  `run_sub_tool_text`; errors/partial output/streaming/input flags match
  `exec_fn`.
- Integration checks: run `tests/integration/test_clear.sh`,
  `test_output.sh`, `test_save.sh`, `test_stash.sh` manually against
  `build-debug/prompt`; add a note `--head` output-only check if no existing
  script covers it. Run full Debug `ctest`, clang-format dry-run, and
  clang-tidy on touched files.

### Phase 2 — Unify execution paths

#### P2.1 Route all in-process tool invocation through one adapter
- **Action:** Consolidate `run_prompt`, `run_sub_tool_text`, and tool execution
  invocation glue so middleware/`exec_fn` selection, error mapping, streaming
  finish, and input-consumed propagation are implemented once.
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

#### P2.4 Extract awaitable session/tool primitives from the agent loop
- **Action:** Make `run_turn_driver` and `tool_batch_runner::execute_batch` await
  tasks instead of synchronous callbacks, and extract the shared primitives agent
  nodes call directly: `ai::open_session(ctx, provider, model)` → `ai::session`,
  `co_await session.turn(prompt)`, `co_await run_tool_calls(ctx, calls, tools,
  permission)`, `session.compact()`, `session.save()`. Preserve background
  polling, repeat detection, hooks, verify command, compaction, and bridge save
  semantics. Do **not** keep `run_agent_loop`/`agent_config`/`agent_request` as
  the target interface (D16).
- **Why:** Agent nodes own their loops (D16); they need awaitable mechanics, not a
  config-driven engine. This is the prerequisite for P2.11.
- **Files/symbols:** `agents/loop.cpp:187-471`, `agents/turn_driver.cpp:128-248`,
  `agents/tool_batch_runner.cpp:116-304`, `agents/bridge.hpp:41-59`,
  `tools/ai.cpp:1195-1228`.
- **Depends on:** P1.1, P2.3.
- **Acceptance criteria:** `test_agent_loop`, `test_agents`, `test_bridge`,
  `test_context_policy`, `test_compaction`, and AI integration tests pass; no
  change to repeat guard, hook order, or cancellation result mapping; primitives
  are callable without `agent_config`/`agent_request`/`agent_display`.
- **Risk:** High.
- **Type:** Migration/Test.

#### P2.5 Extract step-boundary/context state machine into a testable component
- **Action:** Before any middleware move, extract `current_input`/`update_from_sink`
  policy logic into a pure component with tests for every merge/failure/restore/
  clear/passthrough case; keep dispatcher as caller. Document and test the D7 rule
  that direct `ctx.clear()`/`replace_context()`/`append_context()` mutations are
  immediate and non-transactional, and that tools perform fallible work before
  mutating.
- **Why:** The step boundary is the most policy-dense dispatcher logic; extracting
  it first makes later middleware migration safe and reviewable.
- **Files/symbols:** `app/prompt/main.cpp:1384-1514`,
  `runtime/chain_state.hpp:15-24`, `runtime/sink.cpp:43-102`.
- **Depends on:** P0.1, P1.5.
- **Acceptance criteria:** Existing sink integration tests pass; new unit tests
  cover all merge labels and failure policies, plus failed `.flush` leaving context
  intact because the write precedes `ctx.clear()`; dispatcher behavior is
  byte-for-byte identical.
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

#### P2.7 Add context plan/cursor introspection accessors
- **Action:** Expose flattened read-only accessors on `context` (no wrapper
  structs): `previous_tool()`, `next_tool()`, `at_end()`, `at_body_end()`.
  Populate them from chain planning and body sub-plan boundaries; no barrier/sink
  accessors. Keep legacy sink-named aliases only if needed during migration.
- **Why:** Body-taking nodes like `.each` (D18) and hooks need plan/cursor
  awareness without a separate `on_sink` hook or new value structs.
- **Files/symbols:** `runtime/stage.hpp:82-155`, `runtime/chaining.hpp:13-47`,
  `runtime/chaining.cpp:165-192`, `app/prompt/main.cpp:1252-1514`.
- **Depends on:** P1.2, P2.5.
- **Acceptance criteria:** Unit tests cover first/last invocation neighbors,
  `at_end()`, body `.end` boundary (`at_body_end()`), nested body plans, and legacy
  parallel batches reporting argv order; no new wrapper structs or barrier
  accessors.
- **Risk:** Medium (plan semantics).
- **Type:** Refactor/Test.

#### P2.8 Add registration-time hook registry and input/output pipelines
- **Action:** Add a separate registration-time hook registry for `on_tool`,
  `on_input`, `on_output`, and `on_exit` (no `on_sink`); implement `on_tool`
  pre/post invocation hooks (not continuation layers), per-invocation state
  factories for stateful filters, input materialization pipeline, typed output
  event pipeline (`co_yield`/`emit` -> typed `on_output` filters -> captured
  bucket + live writer keyed by event type), dispatcher-owned step-boundary
  stream finishing, and chain-exit invocation. Define ordering relative to
  descriptor finalizers.
- **Why:** Cross-cutting behavior (cosmetic flags, formatting, observation,
  cleanup) must not be reimplemented in every tool invocation.
- **Files/symbols:** `runtime/tool_registry.hpp:125-222`,
  `runtime/stage.hpp:20-155`, `runtime/stage.cpp:10-33`,
  `runtime/finalize.cpp:11-50`, `app/prompt/main.cpp:303-346`,
  `app/prompt/main.cpp:1132-1600`.
- **Depends on:** P0.6, P1.3, P2.1, P2.7.
- **Acceptance criteria:** Hooks registered at startup run in deterministic
  registration order (no numeric priority); `on_tool` runs before/after every
  invocation without consuming the chain cursor; `on_input` runs once per
  input materialization; `co_yield`/`emit` typed events route to their buckets,
  stream chunks, and populate captured buckets consistently; `on_output` filters
  stream chunks and captured output consistently; `on_exit` runs once per chain
  on success/error/abort; no global mutable filter state.
- **Risk:** High (lifetime/pipeline ordering).
- **Type:** Design/Refactor/Test.

#### P2.9 Add universal cosmetic flags via presentation hooks
- **Action:** Parse reserved cosmetic flags (initially `--head`) once before
  execution, strip them from `ctx.args()`, expose `ctx.presentation()` /
  `ctx.head_lines()`, and register a presentation hook at registration time: an
  `on_output` head filter on `out_event` for every invocation. Never apply
  `--head` through `on_input` or to any input/chain
  context. Preserve `--head 0` and `--`/`.exec --`. Remove legacy input-head
  parsing from migrated tools; tools that still need input limiting use a
  tool-specific flag (e.g. `--input-head`).
- **Why:** Cosmetic flags should work on every tool without every tool mentioning
  them.
- **Files/symbols:** `runtime/chaining.cpp:14-163`, `runtime/sink.cpp:43-102`,
  `tools/note.cpp:9-80`, `tools/cli.cpp:116-170`, `app/prompt/main.cpp:865-915`,
  `app/prompt/main.cpp:1384-1514`.
- **Depends on:** P2.8.
- **Acceptance criteria:** `--head` works on migrated tools, context-consuming
  tools, and streaming tools (`.cli`) without per-tool parsing; `--head`
  limits `out_event` output for every invocation and never trims stdin, embedded
  files, restored context, or chain context; existing `test_output.sh`,
  `test_clear.sh`, and chain tests pass; no double parsing during migration.
- **Risk:** Medium–high (flag conflicts/semantics).
- **Type:** Migration/Test.

#### P2.10 Convert callback-based streaming tools to `co_yield` coroutines
- **Action:** Refactor blocking callback-driven drivers (starting with `.cli`
  process streaming; later `.exec`/agent progress as needed) into
  incremental/pull loops that `co_yield` chunks directly, replacing
  `ctx.emit()` callbacks. Keep `ctx.emit()` as the bridge for unconverted tools.
- **Why:** `co_yield` cannot appear inside a normal callback lambda; direct
  coroutine streaming is needed for the target output model and future GUI event
  routing.
- **Files/symbols:** `tools/cli.cpp:116-170`, `tools/exec.cpp:132-232`,
  `core/process.hpp`, `tools/ai.cpp:956-1228`.
- **Depends on:** P2.8, P0.6, P2.4 (for agent progress).
- **Acceptance criteria:** `.cli` streams chunks via `co_yield` with no
  `on_stdout` callback bridge; output order/head/exit-status behavior matches
  baseline; blocking calls remain blocking between yields; `ctx.emit()` remains
  only for tools not yet converted.
- **Risk:** High (process/API refactor).
- **Type:** Migration/Test.

#### P2.11 Collapse the agent layer into ordinary node functions (D16)
- **Action:** Delete `agent`, `agent_info`, `agent_config`, `agent_request`,
  `agent_display`, `agent_result`, `agent_failure`, `loop_spec`, `run_agent_loop`,
  `standard_loop`, `standard_turn_policy`, `session_ops`, `create_agent`,
  `DANA_AGENT`, `workspace::detect`, `project_tools`, and the per-agent classes.
  Port `plain`, `plan`, `build`, `explore` to `node_task <name>(context& ctx)`
  functions that parse their own flags (`parse_agent_flags`), open `ai::session`,
  choose an explicit/default toolset, instructions, and permission, and write
  their own turn/tool loops over the shared primitives. No `standard_loop` helper
  and no repo/project awareness. Make `subagent` invoke the same agent node
  through a call-local context with an exhausted cursor. Point generated
  `.ai.*`/`.chat.*` descriptors at ordinary node functions (no `.barrier`).
- **Why:** Policy must live in the agent node, not in data bags or a loop helper
  threaded through an engine; each agent owns its loop and chain mapping without
  framework changes.
- **Files/symbols:** `agents/agent.hpp`, `agents/loop.hpp`, `agents/loop.cpp`,
  `agents/request.hpp`, `agents/plain.cpp`, `agents/plan.cpp`, `agents/build.cpp`,
  `agents/explore.cpp`, `agents/naming.cpp`, `agents/registry.cpp`,
  `agents/session.cpp`, `agents/prompt_builder.*`, `agents/toolset.*`,
  `tools/ai.cpp`, `tools/subagent.cpp`, `runtime/tool_registry.hpp`.
- **Depends on:** P1.3, P2.3, P2.4.
- **Acceptance criteria:** No `agent_config`/`agent_request`/`agent_runtime`/
  `loop_spec`/`run_agent_loop`/`standard_loop`/`workspace::detect`/
  `project_tools` symbols remain; `plain`/`plan`/`build`/`explore` are node
  functions with node-owned loops; a custom two-phase node test passes; `subagent`
  runs the same node via call-local context; `.note ... .ai.gap` end-of-chain trace
  matches baseline; `test_agent_loop`, `test_agents`, `test_bridge`,
  `test_context_policy`, `test_compaction`, and AI integration tests pass.
- **Risk:** High.
- **Type:** Migration/Test/Refactor.

#### P2.12 Run `.each` body in-process via structured body sub-plan (D18)
- **Action:** Change chain parsing to produce a structured body sub-plan with an
  explicit `.end` boundary for body-taking tools. Rewrite `.each` to loop over
  items in-process, creating a per-item context/state and running body invocations
  one by one through the body cursor until `.end`. Remove fork/exec,
  `PROMPT_INNER*`, and `PROMPT_INNER_ALLOW`; inherit permissions/policy from
  context; perform item substitution in-process; preserve `--list`, `--limit`,
  `--print`, `--json`, `--on-item-error`, `--keep-files`, `{file}`, headers, and
  nested `.each`. Run `--jobs` items sequentially first; parallel items use
  coroutine scopes in P3.8; `--timeout` uses timers/cancellation.
- **Why:** `.each` should compose nodes through the same in-process execution
  model, not spawn child `prompt` processes or serialize through argv/env.
- **Files/symbols:** `runtime/chaining.hpp:13-47`, `runtime/chaining.cpp:14-163`,
  `runtime/stage.hpp:82-155`, `tools/each.cpp:435-600`,
  `tools/each.cpp:652-860`, `app/prompt/main.cpp:865-915`.
- **Depends on:** P1.2, P2.1, P2.7.
- **Acceptance criteria:** `.each` runs body nodes in-process with no child
  `prompt` processes; `.end` boundary and nested `.each` work; item substitution
  and reserved-token rejection preserved; `--print`/`--json`/`--list`/`--limit`/
  `--on-item-error`/`--keep-files`/headers match baseline; timeout/cancellation
  works; existing `.each` integration tests pass.
- **Risk:** High.
- **Type:** Migration/Test/Refactor.

### Phase 3 — Async/cancellation/cleanup

#### P3.1 Add explicit cancellation propagation
- **Action:** Define a cancellation token/service in `context`/executor and
  propagate it through `ctx.next*()`, tool execution, process waits, HTTP sends, and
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
  diagnostic buffering, dispatcher step-boundary stream finishing, parallel
  argv-order emission, and redaction legend placement; fix any adapter divergence.
- **Why:** Streaming callbacks are easy to lose or reorder when execution becomes
  suspendable.
- **Files/symbols:** `runtime/stage.cpp:10-33`, `app/prompt/main.cpp:97-301`,
  `app/prompt/main.cpp:1144-1204`, `app/prompt/main.cpp:1293-1381`.
- **Depends on:** P2.1, P2.6.
- **Acceptance criteria:** New tests pass; existing output/clipboard tests pass;
  no duplicate stream-finish calls.
- **Risk:** Medium–high.
- **Type:** Test/Refactor.

#### P3.3 Decide whether to replace fork-based parallel execution
- **Action:** Only if required by a concrete feature, design a process/worker
  executor that does not fork from a multi-threaded parent; otherwise document that
  fork remains the production parallel mechanism. The final fork-replacement
  decision is recorded in P3.8 after the async executor/cancellation work.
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

#### P3.5 Add executor seam: inline + single-threaded event loop and timers
- **Action:** Implement the D17 executor interface with two modes:
  `inline_executor` (awaitables complete immediately; tests/first slice) and
  `event_loop_executor` (ready queue, `epoll`, timer heap, child-exit notification
  via pidfd or SIGCHLD self-pipe, wake pipe). Add `sleep_for`/`with_timeout`
  awaitables and loop tests using fake fds/timers. No worker threads.
- **Why:** Async primitives need a single owner of readiness/timers without
  introducing thread/fork hazards.
- **Files/symbols:** new `runtime/executor.*`; `app/prompt/main.cpp:479-540`
  (fork invariant), `agents/task.hpp:30-217`.
- **Depends on:** P0.5, P1.1, P2.6.
- **Acceptance criteria:** Inline executor drives existing tests deterministically;
  event loop wakes on fake fd readiness, timers, and child exit; no threads spawned;
  fork parallel batches still pass; ASan clean.
- **Risk:** High (event-loop lifetime/registration).
- **Type:** Refactor/Test.

#### P3.6 Add async process primitives and migrate `.cli`/`.exec`
- **Action:** Add `async::spawn_process(executor, argv, env, stdin)` returning a
  process handle with non-blocking pipe registration, `read_stdout()`/
  `read_stderr()` chunk awaitables, `write_stdin()`, `wait()`, `kill(sig)`, and
  timeout support. Migrate `.cli` streaming and `.exec` child prompt chains to
  async primitives; keep blocking `process::command::run` as compatibility path.
  `.each` no longer uses subprocesses (D18/P2.12).
- **Why:** Processes are the main blocking boundary for streaming tools and
  `.exec` child jobs.
- **Files/symbols:** `core/process.hpp`, `core/process.cpp:162-351`,
  `tools/cli.cpp:116-170`, `tools/exec.cpp:132-232`.
- **Depends on:** P3.5, P2.10.
- **Acceptance criteria:** `.cli` streams via `co_yield` without blocking loop;
  `.exec` timeouts and exit codes match baseline; cancellation kills child and
  reaps it; no zombie/leaked fd under ASan; existing integration tests pass.
- **Risk:** High (process/fd lifecycle).
- **Type:** Migration/Test.

#### P3.7 Add libcurl multi async HTTP and migrate agent streaming/retry
- **Action:** Integrate libcurl **multi** with the event loop via
  `CURLMOPT_SOCKETFUNCTION`/`CURLMOPT_TIMERFUNCTION`; add
  `ai::http::perform_async(executor, req)` and `stream_chunks_async(...)`; migrate
  provider `session.turn` streaming and retry backoff to timers; cancellation
  removes the multi handle. Keep blocking `perform`/`stream_chunks` until providers
  migrate.
- **Why:** Agent turns are the remaining blocking network boundary; timers replace
  blocking retry sleeps.
- **Files/symbols:** `ai/http.hpp`, `ai/http.cpp:488`, `ai/http.cpp:652-676`,
  `ai/providers/*`, `agents/turn_driver.cpp:128-248`, `agents/bridge.hpp:41-59`.
- **Depends on:** P3.5, P2.4.
- **Acceptance criteria:** Mocked HTTP server tests cover streaming chunks,
  timeout, retry/backoff via timers, and cancellation aborting the transfer;
  existing blocking-path tests pass; no leaked curl multi handles under ASan.
- **Risk:** High (libcurl multi integration).
- **Type:** Refactor/Test.

#### P3.8 Add structured concurrency/cancellation and decide fork replacement
- **Action:** Add `async::scope`, `when_all`, `when_any` for parallel `.each`
  items (D18), concurrent stdout/stderr readers, and future parallel tool calls;
  exceptions cancel siblings, results stay deterministic, no detached tasks. Wire
  `cancel_source`/`cancel_token` through context/executor/awaitables. Then decide
  whether in-process coroutine fan-out replaces fork-based parallel batches after a
  shared-state audit, cancellation, and ordering tests.
- **Why:** Structured concurrency prevents leaked tasks and makes cancellation
  deterministic; fork replacement needs evidence and is not assumed.
- **Files/symbols:** `app/prompt/main.cpp:479-540`, `tools/each.cpp:435-600`,
  `runtime/tool_exec.cpp:415-523`, new executor/scope headers.
- **Depends on:** P3.1, P3.5, P3.6, P3.7.
- **Acceptance criteria:** Scope cancellation tests cover exception, external
  cancel, and partial results; no leaked frames/tasks; fork decision recorded; if
  replaced, stress/ASan tests cover parallel chains, `.each`, subagents, and
  cancellation.
- **Risk:** High.
- **Type:** Design/Refactor/Test.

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
| Chain cursor | `next()` runs one step, `next_all()` runs remainder; monotonic/repeatable; short-circuit without calling; dispatcher flushes output/facts/failure policy per step | new middleware test |
| `context` | merged read/write fields preserve env/input; typed `co_yield` events route to captured buckets/live writers; `out()`/`err()` shortcuts; borrowed chain state remains read-only; direct `ctx.clear()` clears accumulated chain context but not `ctx.out()`/emitted output; no accidental mutation of dispatcher state | new middleware test |
| `co_yield` output | `out_event`/`err_event` routing, `out()`/`err()` shortcuts, chunk lifetime for temporaries, streaming order, dispatcher step-boundary finish/flush, callback `emit()` bridge parity | new output-event test |
| Plan/cursor introspection | previous/next tool name/index, `at_end()`, body `.end` boundary (`at_body_end()`), nested body plans, argv order in legacy parallel batches; no barrier accessors | new middleware test |
| Hooks | registration-time ordering; `on_tool` pre/post around every invocation without consuming the chain cursor; `on_input` once per materialization; typed `on_output` preserves streaming/captured parity and flush; `on_exit` on success/error/abort | new hook test |
| Cosmetic flags | `--head` stripped from args, exposed via presentation options, applied as output-only `on_output` filter for every invocation (never input), `--head 0`, `--` escape, streaming `.cli` | new hook/flag test + `test_output.sh` |
| Adapter parity | `exec_fn` vs middleware produce same outcome fields, errors, partial output, streaming flags, `stdin_consumed` | extend `test_executor.cpp` / new test |
| `execute_tool` order | unknown/snapshot/availability/capability/authorize/policy/remote/background/schema/truncate short-circuit order | extend `test_executor.cpp`, `test_tool_exec.cpp` |
| Batch execution | policy engine reuse, guard, on_start/on_result, deny/cancel abort, max calls, JSON report | extend `test_executor.cpp`, `test_tool_exec.cpp` |
| Step-boundary/context | every merge label (`append`/`replace`/`clear`/`passthrough`/`skip`/`abort`), direct `ctx.clear()` semantics, direct mutation ordering (failed `.flush` leaves context intact), restore, failure taint, stdin pending | new unit test around extracted state machine; `test_chaining.cpp` |
| Facts/finalize | declarations first-writer, artifacts last-writer, finalizer once in argv order, failure code mapping | `test_facts.cpp`, `test_finalize.cpp` |
| Agent loop | turn loop, native/text tool callbacks, repeat guard, hooks, verify, cancellation, background injection | `test_agent_loop.cpp`, `test_agents.cpp`, `test_bridge.cpp` |
| Agent nodes (D16) | `plain`/`plan`/`build`/`explore` node functions with node-owned loops, custom two-phase loop, explicit toolsets, `subagent` call-local context reusing the node, `.note ... .ai.gap` end-of-chain past-end `next()` no-op, no agent class/spec/config/`standard_loop`/repo-awareness symbols | new `test_agent_nodes.cpp`; extend `test_agents.cpp`, `test_agent_loop.cpp` |
| `.each` in-process (D18) | structured body sub-plan with `.end`, per-item context/cursor, nested `.each`, item substitution/reserved-token rejection, `--list`/`--limit`/`--print`/`--json`/`--on-item-error`/`--keep-files`, headers, timeout/cancellation, no child `prompt` processes or `PROMPT_INNER*` | extend `test_chaining.cpp`; new `test_each_inprocess.cpp` |
| Async executor (D17) | inline vs event-loop modes, fake fd readiness, timers, child-exit notification, async process streams/wait/kill/timeout, libcurl multi streaming/retry/cancel, scope `when_all`/`when_any` cancellation, no threads spawned | new `test_executor.cpp`, `test_async_process.cpp`, `test_async_http.cpp` |

### 6.3 Integration/differential tests

- Run all existing `tests/integration/*.sh` tests via `ctest`; especially
  `test_output.sh`, `test_clear.sh`, `test_save.sh`, `test_stash.sh`,
  `test_file_filter.sh`, `test_file_dedup.sh`, `test_exec_help.sh`,
  `test_history.sh`, `test_mcp.sh`, `test_acp.sh`, `test_ai_native.sh`,
  `test_ai_sink.sh`, `test_ai_reply.sh`.
- Add a **differential harness** that runs representative chains with legacy
  `exec_fn` and with the middleware adapter, comparing primary output, diagnostic
  output, exit code,
  facts delta, history record, and clipboard behavior. Cover:
  - `prompt note`, piped stdin, `--head` output-only, `--prepend`;
  - normal parallel batch and sequential/filter batch;
  - context failure policies, `--with-context`, `--show-context`, legacy
    `--head`, `.clear`, `.stash`, `.save`;
  - `.each` with multiple items, `--on-item-error`, nested body, and timeout;
    `.exec` child prompt chain;
  - agent `--print-prompt`, a mocked/short agent turn if available, explicit
    toolset selection, and `.note ... .ai.gap` end-of-chain behavior.
- Keep timing assertions out of unit tests; use deterministic inline executor for
  ordering tests and reserve fork/process tests for integration.

---

## 7. Recommended first vertical slice

**Goal:** Prove the coroutine middleware seam end-to-end for one normal tool and
one context-clearing tool **without** changing dispatcher step-boundary ownership,
legacy parallel execution, agent loops, or process-based tools.

**Slice contents**

1. **P1.1** Add the runtime `co_task<T>` primitive and `using node_task =
   co_task<void>;` alias (promoting `agents::task<T>`) with lifetime/exception
   tests.
2. **P1.2** Add merged `context` (old `view` read side + `result` write side +
   monotonic chain cursor, all private behind accessors including `ctx.next()`/
   `ctx.next_all()`, plus direct `ctx.clear()`/context operations)
   and the `exec_fn` adapter.
3. **P1.3** Add optional middleware entry to `tool_descriptor` and route
   `run_prompt` + `run_sub_tool_text` through one invocation helper.
4. **P1.4** Migrate `tools/note.cpp:9-80` to the middleware signature; keep
   existing behavior and tests (except `--head` becomes output-only).
5. **P1.5** Migrate `tools/clear.cpp:11-50` to the middleware signature using
   direct `ctx.clear()`, while the dispatcher keeps failure policy/facts/flush in
   `app/prompt/main.cpp:1443-1514`; mutations are immediate and non-transactional.

**Explicit non-goals for the slice**

- No `execute_tool` pipeline decomposition yet.
- No `run_tool_calls` or agent loop conversion.
- No step-boundary policy move out of the dispatcher.
- No thread pool, no in-process parallel coroutine scheduler, no fork replacement.
- No graph/workflow abstraction.

**Acceptance criteria**

- Existing Debug `ctest` passes unchanged.
- New tests prove: middleware node executes through both top-level and
  `run_sub_tool_text`; `next()`/`next_all()` advance monotonically;
  error/partial-output/streaming/input flags match legacy behavior; `.clear` still
  clears accumulated context via direct `ctx.clear()` and respects failure
  policies; invalid `.clear` args fail before mutating context.
- ASan clean; clang-format/clang-tidy clean for touched files.
- Rollback is simply clearing the optional middleware field/using the adapter's
  legacy path.

**Why this slice first:** it exercises the real merged `context` contract
(read/write fields, input, typed `co_yield` output, streaming, direct context
mutation, dispatcher step boundary) with minimal external I/O and without
destabilizing concurrency or agent state.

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
  step boundaries, output, facts, history, and finalizers
  (`runtime/tool_registry.hpp:72-78`, `app/prompt/main.cpp:865-1600`).
- Existing coroutine infrastructure is minimal and agent-local
  (`agents/task.hpp:1-220`), so a runtime seam can be introduced incrementally.
- Concurrency is process-based in chain batches and nested tools
  (`app/prompt/main.cpp:479-540`, `tools/each.cpp:435-600`), making an immediate
  coroutine scheduler/fork replacement high-risk and unjustified.
- The chain model is linear with sequential runs, not a graph
  (`runtime/chaining.cpp:165-192`); an explicit workflow layer has no current
  evidence-based requirement.

**Conditions/gates before Phase 2:**

1. P0.1 characterization tests and P0.2 inventory complete.
2. P0.4 lifetime/exception/continuation spike and P0.5 fork/thread-safety spike
   pass.
3. P1 vertical slice (`note` + `clear`) passes full Debug `ctest`, ASan,
   clang-format, and clang-tidy.
4. Design decisions D1–D18 have explicit accepted answers for task ownership,
   chain cursor range operations and step-boundary semantics, `context` shape,
   direct `ctx.clear()`/context operations, removal of sink/barrier marking with
   sequential default, hook registration/pipelines, universal cosmetic flags,
   plan/cursor introspection, error mapping, agents as ordinary node functions
   with node-owned loops (no agent class/spec/config/runtime/`standard_loop`/repo
   awareness), in-process `.each` body execution (D18), and the async executor
   model (D17).

**Revisit triggers:**

- A concrete need for non-linear segment dependencies or cross-branch cancellation
  would justify designing an explicit workflow/graph layer.
- Async I/O/concurrency follows D17 (single-threaded event loop, no worker threads
  by default); revisit only if a blocking boundary cannot be adapted cleanly or an
  offload pool becomes necessary, together with the fork/thread-local audit.
- If a blocking boundary cannot be adapted cleanly, keep the legacy `exec_fn` path
  for that tool rather than forcing a partial coroutine rewrite.

---

## Top next actions (dependency order)

1. **Review/approve D1–D18** (especially chain cursor `next()`/
   `next_all()` and dispatcher step-boundary semantics, merged `context`, direct
   `ctx.clear()`/context operations, removal of sink/barrier marking with
   sequential default, hook registration/pipelines, universal cosmetic flags,
   plan/cursor introspection, agents as ordinary node functions with node-owned
   loops and no repo awareness, in-process `.each` body execution, inline
   executor first then single-threaded event loop, keep legacy fork initially).
2. **Add characterization tests** for chain ordering, sink policies, facts,
   finalizers, input, streaming (P0.1).
3. **Inventory all descriptors/hooks/capabilities/nested paths** (P0.2).
4. **Run coroutine lifetime/exception/continuation spike** under Debug ASan (P0.4).
5. **Run fork/thread-safety spike** and document the parallel-batch invariant
   (P0.5).
6. **Run step-boundary/streaming-filter spike** under Debug ASan (P0.6).
7. **Implement runtime `co_task<T>` and `node_task` alias** with compatibility
   alias (P1.1).
8. **Define merged `context`, chain cursor, and `exec_fn` adapter** (P1.2).
9. **Add optional middleware descriptor path** and route `run_prompt` /
   `run_sub_tool_text` through one invocation helper (P1.3).
10. **Migrate `note` and `clear`** as the first vertical slice and run full
    Debug tests/format/lint (P1.4–P1.5).
11. **Gate review:** only after the slice passes, start Phase 2 (`execute_tool`
    pipeline, `run_tool_calls`, context introspection, hook registry,
    universal cosmetic flags, and callback-to-`co_yield` conversion) with
    P2.2/P2.3/P2.7–P2.10.
12. **Collapse the agent layer into ordinary node functions** after P2.3/P2.4:
    delete agent class/spec/config/request/runtime/loop engine/`standard_loop`/
    repo awareness and port `plain`/`plan`/`build`/`explore` to nodes with
    node-owned loops (P2.11, D16).
13. **Run `.each` bodies in-process** via structured body sub-plan/cursor after
    P1.2/P2.1/P2.7: remove fork/exec and `PROMPT_INNER*`, sequential items first
    (P2.12, D18).
14. **Implement the async executor path** after the middleware seam is stable:
    executor seam + timers (P3.5), async process primitives and `.cli`/`.exec`
    (P3.6), libcurl multi HTTP and agent streaming/retry (P3.7), structured
    concurrency/cancellation, parallel `.each` items, and fork-replacement
    decision (P3.8, D17).

---

## Implementation status and deviations

**Naming deviations (accepted during implementation):**

- `context` was renamed to `dana::basic_context` (user decision); all plan
  references to `context&` mean `basic_context&`.
- `ai::session` collides with the existing `dana::ai::session` namespace in
  `ai/session.hpp` (browser-session helpers). The opened provider session
  primitive is therefore `dana::ai::agent_session` (`agents/agent_session.hpp`).
- `standard_turn_policy` was renamed to `standard_policy`
  (`agents/turn_driver.hpp`) and kept as a low-level policy primitive; there is
  no `standard_loop` or agent controller.
- `--head` is universal output-only per D14 (user-owned follow-up); legacy
  input-limiting tools use `--input-head`.

**Completed phases:**

- P1.1–P1.5: `runtime/events.hpp`, `runtime/co_task.hpp`, merged
  `basic_context`, `invoke_tool` adapter, `note`/`clear` vertical slice.
- P2.1–P2.12: single invocation adapter, ordered `execute_tool` pipeline,
  awaitable `run_tool_calls`, `step_boundary` extraction, executor seam,
  plan/cursor introspection, hook registry/input-output pipelines, universal
  cosmetic flags, `.cli` coroutine streaming, agent collapse into ordinary node
  functions (`agents/nodes.*`, `agents/agent_session.*`, `agents/tool_batch.*`,
  `agents/agent_flags.*`, `agents/agent_ui.*`), and in-process `.each` bodies.
- `dana::view` and `dana::result` removed entirely: every tool, helper,
  dispatcher, agent, ACP/MCP path, and test now uses `dana::basic_context`
  directly. Descriptors expose `.step_fn` only; `run_sub_tool*` returns
  `basic_context`; `basic_context::adopt_output` moves a delegated child's
  write state into its parent. Active skills/docs (`AGENTS.md`,
  `chain-contract`, `tool-development`, `sinks`, `tool-calling`) were updated.
- P3.5–P3.8 primitives: `runtime/cancel.hpp/.cpp`,
  `runtime/executor.hpp/.cpp` (`inline_executor`, `event_loop_executor` with
  epoll/timers/fd/child waits), `runtime/async_process.hpp/.cpp`,
  `runtime/async.hpp` (`scope`, `when_all`, `when_any`), and
  `ai/http_async.cpp` (libcurl multi async requests/streams).

**Remaining Phase 3 wiring:**

- P3.1 cancellation into dispatcher SIGINT/timeouts, tool execution, process
  waits, HTTP sends, and agent turns.
- P3.2 streaming/order regression tests.
- P3.3/P3.8 fork decision and structured-concurrency wiring, including parallel
  `.each` items.
- P3.4 legacy adapter removal, sink-role cleanup, and docs/skills updates.
- P3.6 migrate `.cli`/`.exec` to async process primitives.
- P3.7 migrate provider streaming/retry and agent turns to async HTTP.

**Parity audit (P2.4/P2.11):** fixed active-agent notification timing,
double-newline provider-bridge error, and subagent capability/fact/not-found
parity; `test_agent_nodes.cpp` added. `--head` final-output truncation on agent
sinks is intentionally left to the user (they asked not to touch `--head`).
