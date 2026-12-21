---
name: runtime-helpers
description: Reference for the dana runtime/ helpers (basic_context, args, file_scope, file_filter, glob, embed, stage, facts, wire, chain_state, terminal, agent, alias, extract, policy, schema, tool_call, sink, process, co_task, cancel, executor, async_process, step_boundary, hook_registry, tool_exec) so tools reuse them instead of re-open-coding loops.
---

# Runtime helpers (`runtime/`)

Companion skills: `chain-contract`, `file-filter`, `sinks`, `agentic-chains`,
`tool-calling`, `agents`, `history`.

Use these instead of re-open-coding the same loops:

- `basic_context.hpp`: the single invocation type (`dana::basic_context`),
  reached through the dynamically scoped `dana::context` proxy (`.` syntax) that
  the dispatcher binds at synchronous resume boundaries; `dynamic_scope.hpp`
  provides `thread_binding<T>` and the non-movable RAII `dynamic_scope<T>`.
  `basic_context` owns the read side (`name()`, `args()`, `text()`, `index()`, `body()`,
  `prior()`, `env()`, `input()`, `chain()`, `head()`, `granted()`, `api_mode()`,
  `cancellation()`, `exec()`, `presentation()`, `head_lines()`, plan/cursor
  introspection) and the write side (`out()`, `err()`, `diagnostic_buffer()`,
  `published()`, `set_output()`, `emit()`, `write_stdout()`, `write_stderr()`,
  `set_no_clipboard()`, `set_silent()`, `set_clear()`, `set_restore()`,
  `set_restore_append()`, `adopt_output()`, direct chain operations
  `clear()`/`replace_context()`/`append_context()`/`restore()`, and `next()`/
  `next_all()` continuation awaiters). `derive(access, api_mode)` makes a
  narrowed read-side context; `set_cancel_token`/`set_executor` wire the
  middleware seams. See the `chain-contract` skill.
- `co_task.hpp` / `events.hpp`: the lazy move-only `co_task<T>` and
  `using node_task = co_task<void>`, typed `co_yield` output events
  (`out_event`, `err_event`), and `sync_wait` for synchronous callers.
- `invoke.hpp`: `invoke_tool(tool_descriptor const&, basic_context&)` — the one
  invocation adapter; it binds `dynamic_scope` around each synchronous resume
  and hook call. `chaining.hpp`: `parse_chain`, `chain_plan`,
  `prompt_invocation` with raw `body` plus structured `body_invocations`.
  `step_boundary.hpp`: `step_input`/`step_update`/`step_boundary` — the pure
  merge/failure/restore/clear/passthrough/stdin state machine the dispatcher
  drives. `wire.hpp`: `segment_outcome`, `encode_outcome`/`decode_outcome`,
  `drain_all`; `batch_executor.hpp`: the parallel-batch seam.
- `tool_exec.hpp`: the ordered `execute_tool` pipeline over `tool_result`
  (`tool_batch_options`/`tool_execute_options`), shared by text/native agent
  transports and `.tools.run`. `tool_hooks.hpp`: per-call/batch hooks (verify,
  clang-tidy, repeat/read guards). `hook_registry.hpp`: registration-time
  `on_tool`/`on_input`/`on_output`/`on_exit` hook pipelines.
  `catalog_context.hpp`: catalog snapshot context for a tool call.
- `cancel.hpp`: cooperative cancellation — `cancel_source`, copyable
  `cancel_token`, `cancelled_error`, `interrupt_requested()`, and the
  SIGINT/SIGTERM self-pipe (`install_interrupt_handlers()`, `interrupt_pipe_fd()`,
  `drain_interrupt_pipe()`).
- `executor.hpp`: single-threaded async executor seam (`inline_executor`,
  `event_loop_executor` with epoll, timers, fd watches and pidfd child watches).
  `async_process.hpp`: coroutine child-process handle with async I/O, timeout
  and cancellation. `async.hpp`: awaitable convenience wrappers. See the
  `tool-development` skill for the middleware architecture and remaining wiring
  work.
- `args.hpp`:
    - `parse_head_option(args, head_lines, strict)` — the raw `--head` validator.
    - `head_lines_or_throw(strict = true)` — the parser plus the
      `throw usage_error{...}` preamble, for tools that only cap output.
    - `parse_input_head_option(args, head_lines, strict)` /
      `input_head_lines_or_throw(strict = true)` — the tool-specific
      embedded-content cap (`--input-head N`), because `--head` is the universal
      output-only presentation flag.
    - `file_options_or_throw(strict = true)` — the file tools' whole CLI:
      the validated `--input-head N` cap plus the value-less `--num`/`--numbered`
      flag and `--no-dedup`, returned as a
      `file_options {head_lines, numbered, dedup}` (built on
      `is_number_flag(arg)`, whose spellings live in `kNumberFlags`, and
      `kNoDedupFlag`).
    - `positional_args()` / `collect_file_args()` (and `string_views`
      overloads) — the FILE arguments with the `--head`/`--input-head <value>`
      pairs, the `--num`/`--numbered` flags and `--no-dedup` removed.
      `collect_file_args` splits them into `files` (regular files) and `missing`;
      embed the first list and warn about the second. A sibling file tool skips
      what an earlier one emitted through `keys::files`, not by re-embedding it.
    - `file_usage_help(name, tail, pipe, prefix)` and
      `file_options_help(what, show_help)` — the shared usage lines and the
      `--head`/`--num`/`--no-dedup` Options block, so every file tool's help
      stays identical.
- `file_scope.hpp`: the chain-wide file record behind `keys::files` —
  `file_key(path)` (the canonical absolute key), and `file_scope` with
  `seen(path)`, `mark(path)`, `files()` and `fact()` (the ordered union to
  publish). A file tool constructs it from `context.prior()`, skips `seen()` files,
  marks what it emits and publishes `fact()`; `--no-dedup` (`opts.dedup == false`)
  bypasses the skip.
- `file_filter.hpp`: the chain-wide file selection filter behind
  `keys::excluded_files`/`keys::file_root` — `file_filter::from(prior, env)`,
  `empty()`/`has_root()`/`root()`/`exclude()`, `excluded(path)`,
  `resolve(env, arg)`, `candidates()`/`directories()`,
  `rg_globs()`/`grep_excludes()` and `exclude_fact(patterns)`; plus
  `select_files(env, filter)`/`select_directories(env, filter)` and
  `display_path(env, path)`. See the `file-filter` skill.
- `core/glob.hpp`: `dana::glob::match(pattern, text)` (the `*`/`?` matcher
  shared with `core/git.cpp`) and `has_wildcard(pattern)`.
- `embed.hpp`: `infer_lang` (`std::string_view`), `trim_context`,
  `trim_context_nl`, `head_output`, `read_file`, `number_lines(text, numbered)`
  (the `N | line` prefixing `--num` enables), `embed_file`,
  `embed_file_block(file, file_options)`, `warn_missing_file`, `embed_stdin`.
- `stage.hpp`: `environment`, `stream_config`, `stdin_source`, the cheap
  pre-pass `declaration` and post-chain `finalize_view` aggregates, their free
  accessors (`env_of`/`prior_of`/`declared_of`/`known_of`/`access_of`), and
  `run_sub_tool(name, args, stdin_text)` / `run_sub_tool_text(...)`,
  which run another registered tool in-process under the ambient parent context
  and return a fresh `basic_context` by value (how `auto`, `verify`, `run`, `paths`, `reply` and
  `files.grep` compose other tools). The free services taking an `environment`
  are `clipboard_content(env)`, `clipboard_identifier(env)`, `select_files(env)`
  and `resolve_input_file(env, wanted)`. `environment` is a plain data bag built
  once at startup (`core/environment.cpp`'s `make_environment()`, not
  `main.cpp`). The "what does this pasted text identify" policy
  (easytrader/TSETMC/Codal URLs, ISIN, insCode, a short Persian symbol) lives
  beside the clipboard it reads: `core/clipboard.hpp`'s
  `clipboard::detect_identifier()`.
- `facts.hpp`: the fact store and `keys::`; `chain_state.hpp`: the dispatcher's
  accumulated text plus known facts and the redaction/incomplete flags.
- `terminal.hpp`: `terminal::id {sid, tty, key}`, `current()` (the
  `PROMPT_TERMINAL_SID`/`PROMPT_TERMINAL_TTY`/`PROMPT_TERMINAL_KEY` overrides
  first, then `getsid(0)` and the controlling tty), `same()` (the identity
  comparison: an opaque key wins when both sides carry one, otherwise the
  session ids must agree and a differing tty rejects a recycled pid),
  `describe()` and `scope()` (the filesystem-safe `key-…` / `sid-…[_tty-…]`
  name; `ai/state.cpp`'s `state::terminal_scope()` keeps the same encoding, and
  `.ai.reply` uses it to find the provider state this terminal wrote). The
  history store is its first user (`.last`, `--here`), but it
  is deliberately history-agnostic so any future per-terminal feature can share
  the same "a place, not a global" identity.
- `agent.hpp`: the `.exec`/`.each` command helpers (not the AI agent layer) —
  `is_selector_token` (a thin delegating wrapper over
  `extract::is_selector_token`), `split_command` (quotes/backslashes,
  compound-syntax refusal), `join_argv`, `parse_exec_args` (`.exec`'s own flags
  plus command/selector split), `program_name`, `static_exec_commands` (the
  `.exec` programs a `.each` body will run, nested bodies included) and
  `validate_exec_template` (a malformed `.exec`, before any item runs).
- `alias.hpp`: the path-aliasing table behind `.paths.hide`/`.paths.reveal` and
  the `.ai.<provider>.<agent>` workspace — `table` (`add`, `add_hide_only`, `add_path`,
  `hide`, `reveal`, `show_path`, `describe`), `placeholder_for`,
  `workspace_header`, `for_environment` and the `keys::path_alias` codec
  `encode`/`decode`. See the `agents` skill.
- `extract.hpp`: the extractor registry and selector layer shared by the four
  agentic tools and the CLI — `register_extractor`, `is_extractor_name`/
  `sorted_extractors`, `parse_selection`/`parse_plan`/`format_plan`/`primary`,
  `is_selector_token`, the contract renderer and `extract::run` (plus
  `complete_selector`, the completion callback the tools register). See the
  `agentic-chains` skill.
- `policy.hpp`: the permission engine — `engine::require(argv)`,
  `require_chain(tokens)`, `require_tool(name, argv)`, `decide`/`decide_tool`,
  `set_yes`, the rule sources, the guarded built-in read-only allowlist (plus
  path-scoped `edit`/`write`) and the `/dev/tty` ask.
- `schema.hpp`: a tool's optional typed tool declaration — `input`, `parameter`,
  `operand`, the `*_flag`/`multi_flag`/`argument`/`make_input` factories,
  `from_help` (the catalog-only schema from a tool's own `Options:` block),
  `to_json`/`to_markdown`/`render_options` and `complete` (see the
  `tool-calling` skill). The declaration rides on `tool_descriptor::input`;
  there is no separate registry.
- `tool_call.hpp`: the JSON face of that declaration — `schema::to_json_value`,
  `schema::parse` (a model's `input` object → argv), `tool_call::extract`
  (finding `{"tool": …}` blocks in an answer), `to_argv` and `format_result`.
  JSON lives here so tool translation units do not pay for nlohmann.
- `sink.hpp` / `sink_types.hpp`: sink support — `parse_sink_args`,
  `render_sink_help`, `trim_context_lines` and the legacy `run_sink_tool` (a
  pending cleanup; new code writes through `context.write_stdout`/
  `context.write_stderr`). See the `sinks` skill.
- `core/process.hpp`: `process::command` / `run_command(argv, stdin, env,
  timeout)` — fork/exec, no shell, no quoting. `on_stdout`/`on_stderr` tee each
  chunk while still accumulating it, and the poll loop enforces the timeout
  while reading. `run_command` defaults to 30 s, so a long fetch passes its own
  timeout (`tse_data::run_tool` allows 10 min and turns a timeout, non-zero exit
  or empty dataset into a `prompt <name>: bin/<tool> …` message).
  `core/fs.hpp::bin_tool` locates sibling `bin/` tools (exe dir → git root →
  cwd → `$PATH`).
