# Coroutine middleware migration — working progress notes

## Current state (commit 5c62b33)
- P1.1–P1.5, P2.1–P2.12 (except P2.4/P2.11 agent collapse), P3.5–P3.8 primitives done.
- Debug build + 90/90 ctest pass with `env -u NO_COLOR ctest --test-dir build-debug --output-on-failure -j 8`.
- Working tree clean at start of P2.4/P2.11 work.

## P2.4/P2.11 design (in progress)
- `ai::session` name collides with existing `dana::ai::session` namespace (`ai/session.hpp`).
  Use `dana::ai::agent_session` and record deviation in SKILL.md.
- New files:
  - `agents/agent_flags.hpp/.cpp`: plain `agent_flags` + `parse_agent_flags(basic_context const&)`;
    provider resolution/active-agent env moved from `tools/ai.cpp`.
  - `agents/agent_ui.hpp/.cpp`: display helpers moved from `tools/ai.cpp` anonymous namespace
    using `ctx.emit(err_event)` / live stdout writer.
  - `agents/agent_session.hpp/.cpp`: `ai::agent_session` wrapping `opened_transport` +
    `open_session(...)` coroutine, `co_await session.turn(...)`, `save()`, compaction helpers,
    chat handoff/fallback/context-limit retry logic moved from old `run_agent_loop`.
  - `agents/tool_batch.hpp/.cpp`: `tool_batch_state` + awaitable `run_text`/`run_native`
    replacing `tool_batch_runner` (repeat guard, hooks, verify, display via ctx).
  - `agents/nodes.hpp/.cpp` + per-node files: `plain_node`, `plan_node`, `build_node`,
    `explore_node`, `dispatch_agent_node`, constexpr node table; each node parses own flags,
    opens session, chooses toolset/instructions/permission, owns turn/tool loop, maps result
    to ctx + facts.
- Keep `agents/turn_driver.hpp/.cpp` as low-level awaitable primitive (`run_turn_driver`
  returns `co_task<loop_result>`; sync callbacks for now) used by ACP/tests; rename
  `standard_turn_policy` -> `standard_policy` (P2.11 delete requirement).
- Delete `agents/agent.hpp`, `request.hpp`, `loop.hpp/.cpp`, `plain/plan/build/explore.cpp`
  old classes, `registry.cpp`, `session.hpp/.cpp`, `tool_batch_runner.*`, `task.hpp` shim
  (update tests to `runtime/co_task.hpp`).
- `agents/naming.cpp`: generated descriptors use `step_fn` pointing at node functions;
  `agents/naming.hpp` keeps `parse_agent_prompt`/`is_agent_prompt_name`/`register_agent_prompts`
  and `agent_mode`; drop `kActiveAgentEnv`? keep env name in agent_flags.
- `tools/ai.cpp`: static bare provider descriptors use `step_fn = &run_agent_prompt_node`
  (preserves legacy `PROMPT_AI_TOOL=1` external path for bare names, else dispatch node);
  delete old `loop_cli`/`parse_loop_args`/`execute_ai_loop`/`run_agent_prompt`.
- `tools/subagent.cpp`: call-local `basic_context` with exhausted cursor running same node
  function directly (no child process / run_sub_tool_text).
- `acp/agent.cpp`: use `agents::agent_nodes()` for initialize, `parse_agent_prompt`/node table
  for names, keep `run_turn_driver` via `sync_wait`, replace `kActiveAgentEnv` constant.
- Tests: `test_agents` uses node table + co_task; `test_agent_parity` explicit-arg prompt
  builders; `test_agent_loop` wraps `run_turn_driver` in `sync_wait` and uses `standard_policy`.
- Prompt builder signatures drop `agent_config`: explicit `model`, `tools_filter`, `read_only`,
  `agents` args (or a small `prompt_options`? D16 says explicit args).

## P2.4/P2.11 status (implemented)
- Old agent framework deleted; new node/session/tool-batch/flags/UI files created.
- `tools/ai.cpp`, `tools/subagent.cpp`, `acp/agent.cpp`, `agents/naming.cpp`,
  `agents/prompt_builder.*`, `agents/turn_driver.*` migrated.
- `tests/unit/test_agent_nodes.cpp` added: custom two-phase node, subagent
  call-local context with a fake provider, `--print-prompt` for plain/plan,
  `.note ... .ai.plain` end-of-chain trace.
- `test_agents`, `test_agent_parity`, `test_agent_loop`, `test_task` updated.
- Debug build + full ctest passing (with `env -u NO_COLOR`).
- SKILL.md updated with naming deviations (`basic_context`, `ai::agent_session`)
  and implementation status.

## Parity audit fixes
- `activate_agent` now only updates `DANA_ACTIVE_AGENT` and returns whether it
  changed; `agent_session::prepare()` notifies `ask_bridge::agent_selected`
  after `--list`/`--print-session` early returns and successful `prepare_sink`
  (matches old timing).
- "no provider bridge is open" stderr keeps the old double trailing newline.
- `subagent` again checks capability coverage, copies parent facts, reports a
  missing prompt tool through `tool_error` (mapped to `subagent:` internal
  error), and invokes via `invoke_tool` with an exhausted call-local cursor.
- `runtime/async_process.cpp` cancel-poll timer no longer creates a
  shared_ptr self-cycle (fixes `test_event_loop` LeakSanitizer failure).
- Known intentional/user-owned drift: `--head` final-output truncation on
  agent/provider sinks is left for the user per their instruction not to touch
  `--head`.

## `view`/`result` removal (completed)
- `dana::view` and `dana::result` deleted from runtime entirely; `basic_context`
  is the sole invocation/output type across runtime, tools, agents, ACP/MCP,
  dispatcher, and tests.
- Descriptors use `.step_fn` only; `preflight` takes `basic_context const&`;
  `run_sub_tool*` returns `basic_context`; `basic_context::adopt_output` moves
  delegated child output/flags/stream wiring into the parent.
- `tools/reply.cpp` uses `basic_context` child + `adopt_output`; `subagent`
  constructs child context directly; `files_grep`/`run`/`paths`/`verify` use
  accessors.
- Active skills/docs (`AGENTS.md`, `chain-contract`, `tool-development`,
  `sinks`, `tool-calling`, `tools/new.cpp` template) updated to `basic_context`.
- Debug build + full 91/91 ctest passing (with `env -u NO_COLOR`).
