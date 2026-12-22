---
name: tool-development
description: Work on the dana native C++ tool dispatcher. Covers chain parsing, the build/test/lint workflow, how to add or change a tool or sink registration, and how to port an external bin/ script into native C++.
---

# Tool Development — `dana`

This directory builds the `prompt` command: a native C++ dispatcher where every
tool is a `tools/<name>.cpp` that registers itself. There is no scripting
runtime and no prompt-file scanning; the repo-wide guide is `../AGENTS.md`, and
this skill is the working guide for this subtree.

Companion skills: `chain-contract` (basic_context/facts), `sinks`,
`prompt-files-and-functions`, `agentic-chains`, `compression`, `history`,
`runtime-helpers`, `completion`, `tool-calling`, `agents`, `file-filter`,
`dogfooding` (use `prompt` itself to gather context and review changes).

## Repository layout

- `tools/<name>.cpp` — one self-registering tool per file.
- `runtime/` — the dispatcher and shared helpers (the old "SDK"): chaining,
  `basic_context`, facts, sinks, history, schema, extract, alias, coroutine
  runtime (`co_task`, executor, cancellation), and so on.
- `core/` — process, filesystem, git, glob, clipboard, strings, environment.
- `extract/` — one self-registering Markdown extractor per file.
- `compress/` — one self-registering compressor per file.
- `ai/` — the native AI engine (transport, providers, state, CLI).
- `app/prompt/main.cpp`, `app/md-extract/main.cpp`, `app/ai/main.cpp` — the
  three executables (`prompt`, `md.extract`, `ai.cli`).
- `tests/unit/` and `tests/integration/` — unit tests and shell scripts.

## Coroutine middleware architecture

The execution model is a coroutine middleware pipeline:

- **Node shape.** Every tool/agent is a lazy coroutine
  `dana::node_task node()`, where `using node_task = co_task<void>`
  (`runtime/co_task.hpp`). `co_task<T>` is move-only, propagates exceptions, and
  is driven by `sync_wait` when a synchronous caller needs a result. Nodes take
  no context parameter.
- **One context, dynamically scoped.** `dana::basic_context`
  (`runtime/basic_context.hpp`) merges invocation input, captured output, result
  flags, published facts and the chain cursor. Code reaches the active context
  through the ambient `dana::context` proxy with `.` syntax (`context.args()`,
  `context.out()`, `context.emit(...)`). The dispatcher binds it at synchronous
  resume boundaries with `runtime/dynamic_scope.hpp`; never keep a
  `dynamic_scope` local across a real coroutine suspension. `view` and `result`
  no longer exist. Fields are private; tools use accessors/mutators and direct
  chain operations (`context.clear()`, `context.replace_context()`,
  `context.append_context()`, `context.restore()`). Context mutations are
  immediate and non-transactional: do fallible work before mutating.
- **Typed output.** Nodes emit `out_event`/`err_event` via `co_yield chunk`,
  `co_yield out(chunk)`, `co_yield err(chunk)` or the callback bridge
  `context.emit(...)`. `context.out()`/`context.err()`/`context.diagnostic_buffer()`
  are the captured buckets; `context.write_stdout`/`write_stderr` route through the
  same pipeline. Streaming is order-preserving; parallel outcomes are emitted in
  argv order.
- **Continuation.** `co_await context.next()` runs the next invocation through the
  dispatcher step boundary, then resumes the caller; `co_await context.next_all()`
  runs all remaining invocations. A node that never calls `next*` ends the chain
  at the current step. The dispatcher owns the step boundary
  (`runtime/step_boundary.*`): output flush/finish, facts merge, failure policy,
  restore/clear/passthrough/stdin rules. Hooks never own continuations.
- **Plan/cursor introspection.** `context.previous_tool()`, `context.next_tool()`,
  `context.at_end()`, `context.at_body_end()` and `context.body_plan()` expose
  flattened read-only chain/body navigation; no wrapper structs or barrier
  accessors.
- **Hooks.** Tool-specific hooks stay on `tool_descriptor` (`preflight`,
  `declare`, `finalize`, guards, after-call/batch). Cross-cutting hooks live in
  `runtime/hook_registry.*`: `on_tool` pre/post, typed `on_input`/`on_output`
  filters, and `on_exit`. There is no `on_sink`.
- **Universal cosmetic flags.** `--head` is parsed once before invocation,
  stripped from `context.args()`, exposed via `context.presentation()`/`context.head_lines()`,
  and applied as an output-only `on_output` filter for every invocation. It never
  limits stdin, embedded files or chain context; tools needing an input cap use
  `--input-head`.
- **Agents.** Agents are ordinary node functions (`agents/<name>.cpp`, table/dispatch in `agents/nodes.*`), not a class
  or framework; shared mechanics are primitives (`agent_session`,
  `run_turn_driver`, `tool_batch_state`, `agent_flags`, `agent_ui`). See the
  `agents` skill.
- **`.each`.** `.each` runs its structured body sub-plan in-process, not via
  child `prompt` processes; nested loops are capped at depth 2. See the
  `agentic-chains` skill.
- **Async model.** The target is a single-threaded event-loop executor
  (`runtime/executor.*`: epoll, timers, fd/pidfd watches) with no worker threads
  by default; blocking calls remain blocking until migrated. Cooperative
  cancellation uses `cancel_source`/`cancel_token` (`runtime/cancel.*`), async
  child processes use `runtime/async_process.*`, and structured concurrency
  (`runtime/async.hpp`: `scope`, `when_all`, `when_any`) keeps results
  deterministic and cancels siblings on failure. Legacy fork-based parallel
  batches remain behind the executor seam until the fork decision; the target
  default is sequential execution. No workflow/graph layer is planned; agents
  have no repo/project awareness in this scope.

### Remaining middleware work

- Wire cancellation into dispatcher SIGINT/timeouts, tool execution, process
  waits, HTTP sends and agent turns; add pre-start/mid-process/mid-agent tests.
- Add streaming/order regression tests for live vs captured output, diagnostic
  buffering, step-boundary stream finishing, argv-order emission and redaction
  placement.
- Decide fork replacement after shared-state audit, cancellation and ordering
  tests; wire structured concurrency and parallel `.each` items if kept.
- Remove transitional adapters and sink-role marking: drop `chain_role::sink`/
  barrier partitioning, legacy `run_sink_tool`/`sink.*` hacks, and any leftover
  adapter paths; keep docs in sync.
- Migrate `.cli`/`.exec` to async process primitives and provider
  streaming/retry/agent turns to libcurl multi async HTTP.
- `--head` behavior is user-owned; do not change it without direction.

## Chain parsing

`parse_chain` (`runtime/chaining.cpp`) turns argv into invocations. A `.name`
or `-name` shorthand (or a bare head token) is looked up as a tool name. In
the head position (nothing has matched yet) an unresolved shorthand is a hard
error (exit 2), so a typo like `prompt .dfsgfdsgfdgfds` is never silently
swallowed by the `auto` fallback. A path-like token containing `/`
(`prompt ./build.log`) is kept as an ordinary argument, and after the first
tool has matched every `.foo` token is that tool's argument
(`prompt .files .env`), so post-match scope is unchanged. Bare words still
fall through to `auto` — that is how leading file/identifier args reach it.

## Build, test, lint

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build -j 8   # Release
cmake -S . -B build-debug -DCMAKE_BUILD_TYPE=Debug
cmake --build build-debug -j 8 && ctest --test-dir build-debug               # Debug + tests
clang-format -i $(git ls-files '*.cpp' '*.hpp')
clang-format --dry-run -Werror $(git ls-files '*.cpp' '*.hpp')
clang-tidy -p build $(git ls-files '*.cpp' ':!tests')                        # zero findings
clang-tidy -p build-debug $(git ls-files 'tests/**/*.cpp')                   # zero findings
cmake --install build --prefix "$HOME/.local" --component prompt              # bin/prompt, bin/md.extract, bin/ai.cli + ai.* symlinks
```

The build type is **not** defaulted (only the `Debug` branch adds the warning
flags), so pass `-DCMAKE_BUILD_TYPE=Release` for the installed binary — a bare
`cmake -B build` yields an unoptimised no-config binary. `Debug` adds
`-g3 -Wall -Wpedantic -Wextra -Wconversion -Wshadow -fsanitize=address` and must
stay warning-free under **both GCC and clang**.

`enable_testing()`/`add_subdirectory(tests)` only run in a `Debug` build, so use
`build-debug` for `ctest`. `.clang-tidy` is treated as warnings-as-errors; the
whole tree must stay clang-format clean. `CMakePresets.json` also provides
`default`, `dev`, `dev-clang` and `clang` presets.

## Adding or changing a tool

- **One file = one tool.** A tool is `tools/<name>.cpp` implementing
  `static dana::node_task execute_<name>()` (using the ambient `dana::context`)
  and `static void render_help_<name>(std::ostream&)`, ending with one registration:

  ```cpp
  DANA_TOOL({
      .name           = "<name>",
      .summary        = "<summary>",
      .render_help_fn = &render_help_<name>,
      .step_fn        = &execute_<name>,
  });
  ```

  `DANA_TOOL` expands to an anonymous-namespace `bool const` whose initializer
  calls `dana::register_tool(tool_descriptor)`, so there is no variable to
  name and no `[[maybe_unused]]` to remember. CMake globs `tools/*.cpp`, so no
  other file changes; registration runs at static-init time when `dana_lib` (a
  shared library) is loaded, and every executable references its symbols so the
  linker keeps the `DT_NEEDED` entry.
  The registry is a fixed array of `tool_registry_capacity` (250) slots; a
  build that registers more aborts at startup (`register_tool` prints and
  calls `std::abort`) rather than silently dropping a tool, and
  `test_chaining` asserts the catalog fits.
  A data tool and its data-free lens may share one file when they belong
  together (`tse_intraday.cpp` registers `tse.intraday` and
  `tse.intraday.analysis`); call `DANA_TOOL` once per tool.
- `<summary>` is the first help paragraph verbatim; it is what `prompt list`
  prints. The help's first line must be `Usage: prompt <name>`.
- `.tool_summary` is optional. Set it when the model-facing description should
  differ from the catalog summary (`.write` says "Write text to a file…" to a
  model, but its `prompt list` summary talks about the accumulated chain
  context). It defaults to `.summary`.
- The name is passed explicitly because dotted/dashed names (`git.diff`,
  `tse.find`, `clang-tidy`) cannot be derived from the identifier.
- A **sink** currently sets `.role = chain_role::sink` (see the `sinks` skill),
  but that role marking is transitional: the middleware target makes every node
  an ordinary sequential step through the dispatcher step boundary. It needs
  only its executor, help renderer and stream flag; the dispatcher owns the
  shared flags and the step ordering.
- A tool that **embeds file content** sets `.files = file_effect::embeds`, and
  one that **changes the chain-wide file filter** (`.files.only`,
  `.files.exclude`, `.files.scope`) sets `.files = file_effect::filters`; both
  serialize a batch so a later segment sees their facts. The enum makes the old
  illegal `emits_files`+`filters_files` pair unrepresentable.
- Every field beyond `.name`/`.summary`/`.render_help_fn`/`.step_fn` has a
  default, so only the non-defaults are written: `.complete_fn`, `.preflight`,
  `.declare`, `.finalize`, `.stream_output = false`, `.keeps_stdin = true`,
  `.takes_body = true`, `.record = false`, `.files`, and `.input`.
  Designated initializers must follow the declaration order in
  `runtime/tool_registry.hpp`; the struct is ordered so the common fields come
  first.
- `.record` (default `true`) opts a tool out of the history store; the
  `.history*` family sets it to `false`, since browsing the store must not append
  to it.
- `.preflight` runs before any batch executes (cheap validation only); `.declare`
  publishes argv-derived facts before the batch (see `chain-contract`).
- `.finalize` is the **post-chain** hook, set on the same descriptor
  (`.finalize = &finalize_commit`). `runtime/finalize` runs it once per
  descriptor in argv order, after every segment has finished, on both the sink
  and no-sink paths, with the final `finalize_view`
  (`args`/`env`/`known`/`text`/`incomplete`). It throws `tool_error` on failure
  and the runner prints it and returns the exit code, like a preflight. Use it
  when a tool must act on what a *later* sink produced — only `.commit`'s
  `+apply` needs it today, to stage and commit the AI message.
- `.input` is the tool's typed tool declaration (`schema::input`, built with
  `schema::make_input({...}, {...})`). A tool that sets it is a *callable
  tool*: `.tools --for chat` advertises it and `.tools.run` can execute a model's
  JSON call against it. The descriptor's name and `tool_summary` are the tool's
  identity; the schema carries only parameters and operands.

- `--` ends option parsing for **every** tool: `invocation_wants_help` stops
  scanning there, so `.exec -- shutdown -h now` passes `-h` to the command
  instead of rendering help. Do not add a per-tool exception for this.

## Porting an external `bin/` tool into a tool

A tool that shells out to `dana::fs::bin_tool("name", ...)` can usually be
made native. Do this when the tool is a self-contained script (bash/Python) and
the tool is its only caller.

1. **Read the contract, not just the happy path.** Open the script and the
   tool together (`prompt .read SCRIPT tools/<name>.cpp` — see the
   `dogfooding` skill). Note: argument parsing and the `Suite Test`-style
   combinations, file discovery, dedup/order, the exact stdout bytes, every
   stderr message, exit codes, and whether stdin is consumed or embedded.
2. **Keep the tool's CLI, then decide how faithful to be.** The tool's help
   is the contract. Implement the subset it documents; if the old tool passed
   extra forms through to the script (explicit files, two-token names), preserve
   them or update the help deliberately.
3. **Reuse the core helpers instead of re-opening loops.** `git::tracked_files`
   for the index, `git::grep` for a boolean search, `text::regex_escape`,
   `text::strip`, `text::split_lines`, `embed::trim_context_nl`, and
   `process::run_command` only when a real external tool is unavoidable. Put
   one-off helpers in an anonymous namespace in the tool file; add a
   `core/` module only when a second caller appears.
4. **Match the bytes.** The tool output is consumed by chains and compared in
   reviews. Mirror separators, trailing newlines, the `// File:`/`// Test:`
   headers, the `--head` trimming, and the no-match/usage messages exactly.
5. **Verify against the original.** Create a throwaway git repo with fixtures
   (macros, comments, strings, raw strings, nested braces, duplicate suites) and
   diff the old script's output against the new tool's fenced output and
   stderr for several queries (`--exact`, prefix, slash/macro forms, missing
   names, explicit files). Then build Release + Debug, run
   `clang-format -i`, and `clang-tidy -p build` on the file. Newer LLVM
   clang-tidy reports baseline warnings that existing tools also emit; fix the
   ones in your new code and do not chase the pre-existing noise.
6. **Finish with a dogfooding review** (`prompt .verify .chat.dseek
   --no-thinking`) before declaring the port done.
