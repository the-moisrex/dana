---
name: chain-contract
description: The dana tool contract (basic_context, errors, stdin, parallelism), the facts channel and its merge rules, the output byte rules, and text rendering conventions.
---

# Chain Contract

Companion skills: `tool-development`, `file-filter`, `sinks`, `history`.

## Prompt contract

One type owns the invocation: `dana::basic_context` (`runtime/basic_context.hpp`)
is everything a segment may **read** and everything it may **produce**. Tools
are middleware nodes (`dana::node_task node()`) that emit typed output events
(`co_yield chunk`, `co_yield out(chunk)`, `co_yield err(chunk)`) or write
through the ambient context directly. The current context is accessed through
the dynamically scoped `dana::context` proxy with `.` syntax
(`context.args()`, `context.out()`, `context.emit(...)`); the dispatcher binds
it at each synchronous resume boundary via `runtime/dynamic_scope.hpp`. Never
store a `dynamic_scope` across a real coroutine suspension. Today independent
segments without piped stdin still run in forked parallel batches on independent
per-segment contexts and never share mutable chain state; the middleware target
is sequential execution by default, with any parallel batch opt-in behind the
executor seam.

- **Reading** (`context.`): `context.name()`, `context.args()` (a span — `.empty()`,
  `.size()`, indexed), `context.text()` (the accumulated chain context, which a
  sink reads), `context.body()` (the raw `.each` body tokens, empty for every tool
  that is not registered with `takes_body`; `context.body_plan()` exposes the parsed
  structured body invocations) and `context.stream()` (the
  live-terminal writers, set by the dispatcher for a streaming sink only).
  `context.prior()` holds facts earlier segments declared or published,
  `context.env()` (`git_root`/`exe_path`/…), `context.input()` is the shared stdin, and
  `context.chain()` is the chain state when the invocation runs inside a chain.
  `declaration`/`finalize_view` follow the same pattern with
  `prior_of`/`env_of`/`declared_of` and `env_of`/`known_of`.
- **Writing** (`context.`): `context.emit(...)`/`context.write_stdout(...)`/`context.out()`
  (stdout — sanitised, piped onward, clipboarded), `context.write_stderr(...)`/
  `context.err()` (stderr, exit stays 0), `context.diagnostic_buffer()` (old
  `result.err` diagnostics), `context.published()` (facts later segments read),
  `context.set_no_clipboard(...)`, `context.clear_requested()`, and the direct chain
  operations `context.append_context(...)`, `context.replace_context(...)`,
  `context.clear()`, `context.restore(...)`.
- **Fail by throwing** (`runtime/errors.hpp`): `usage_error` (exit 2),
  `soft_error` (exit 1), or `tool_error` with `message`, `partial_output`,
  `no_clipboard`, `stdin_consumed`. `main.cpp` catches them once; a failed
  tool's partial stdout is still accumulated and the chain continues.
- **Stdin:** chained tools share the **original** piped stdin, and it is
  spend-once: a tool that reads it calls `context.input().spend()`
  (`context.input().text()`, then `context.input().spend()`, with
  `embed_stdin(context.input().text(), …)` formatting it). `context.input().piped()`
  says a pipe was attached at all; `context.input().available()` says nobody has
  read it yet.
- **Parallelism:** with no piped stdin the dispatcher currently runs independent
  segments in parallel (forked children; tools must not assume they are the only
  segment running) and emits their results in argv order. Piped stdin keeps the
  chain sequential. A forked segment sees the **declarations** collected before
  the batch (that is what they are for) but never a sibling's `context.published()`
  artifacts: those are folded back by the parent once the batch completes, and
  only later runs read them. A batch containing a file source (`file_effect::embeds`)
  or a file-filter step (`file_effect::filters`) is therefore run **sequentially**, in
  argv order, with each finished segment's artifacts merged into the next one's
  prior facts, which is what lets a later file tool skip what an earlier one
  emitted and see the filter an earlier `.files.exclude`/`.files.scope` set.

### Facts (`runtime/facts.hpp`)

Facts are the only inter-tool channel: an ordered string→string store with
well-known keys in `enum struct dana::keys`. Values are length-prefixed on the
wire, so any content (newlines, UTF-8) survives. There are exactly two write
points, with two merge rules:

- **Declarations** — `register_tool`'s `declare` hook, a
  `void declare_<name>(declaration& d)`. They run in the parent _before_ any
  batch forks and keep the **first** writer, so parallel siblings agree on
  identity derived purely from `d.args`/`d.env` (cheap: no I/O, no fzf, no
  network; a failing declaration is swallowed and the segment falls back to its
  own arguments).
- **Artifacts** — `context.published().set(key, value)` after a successful segment, with
  the **last** writer winning, i.e. the nearest successful preceding segment.
  That is exactly what `.save`'s filename wants.

One agreement rides on this today: `tse_data::declare_identifier` publishes
`keys::tse_symbol` once per chain, so `.tse foolad .tse.codal` and the reverse
order resolve the same instrument. `.delegate` and `.expect` publish
`keys::expect` (a newline-separated plan of `[NAME=]SELECTOR` entries) so
`.extract`, `.exec` and `.each` need no selector of their own; `.save` declares
`keys::save_wants_name` (a presence-only marker, with no target of its own) so
`.delegate` can ask the AI to name the file. File tools share `keys::files`
(`files.emitted`), the newline-separated canonical paths whose content the chain
has already embedded: a tool builds a `file_scope` from `context.prior()`
(`runtime/file_scope.hpp`), skips `seen()` files, `mark()`s what it embeds and
publishes the ordered union as its artifact, so
`prompt .read.grep X .files.grep X .files X .read X` embeds each file once. A
tool opts in with `.files = file_effect::embeds` (which serializes a batch
that contains one) and
`--no-dedup` (`runtime/args.hpp`'s `kNoDedupFlag`, carried in `file_options.dedup`)
re-emits a file for a continuation read like `.read X --offset 100`. Facts are
deliberately opt-in: add a key when two tools genuinely cannot work it out
from their own arguments, not as a general channel.

The chain-wide file filter rides the same channel: `.files.only` publishes
`keys::included_files` (`files.included`, blank-line-separated AND groups of
newline-separated OR patterns), `.files.exclude` publishes
`keys::excluded_files` (`files.excluded`, newline-separated patterns that
accumulate) and `.files.scope` publishes `keys::file_root` (`files.root`, an
absolute directory, last writer wins). Every file tool builds a
`file_filter` from `context.prior()` (`runtime/file_filter.hpp`) and applies
`selected()` before `file_scope` dedup and emission; a filter step sets
`.files = file_effect::filters` (also serializing a batch). See the `file-filter` skill.

The fork wire (`runtime/wire.hpp`) carries a `segment_outcome` — stdout, stderr, the
separate stderr buffer, the published facts, the output flags and the exit
status — as one length-prefixed blob per child; `drain_all()` polls every child
pipe at once instead of draining them in turn. The same `segment_outcome` shape
is what the extracted `step_boundary` consumes for every invocation, including
in-process `.each` bodies.

## Output bytes

The dispatcher's output is the contract the tests and the AI-facing prose rely
on; there is no other implementation to stay compatible with. Three behaviours
are deliberate and worth keeping in mind:

- **One text-fold rule.** Every emitted segment goes through
  `text::append_block` (`core/strings.{hpp,cpp}`): the block is trimmed of
  leading and trailing newlines, an empty segment contributes nothing (no stray
  separator), consecutive blocks are separated by exactly one blank line, and the
  buffer ends with exactly one newline. The chain context (`chain_state::append`),
  the stdout accumulator, the clipboard builder (`output_emitter`) and the history
  replay (`final_output`) all share it, so stdout, the clipboard and the
  context a sink receives have the same shape. Tools therefore never trim their
  own output for presentation — except `.c.p`, which normalizes before its own
  `--head N` so the cap counts real content lines.
- The dispatcher prepends a one-line **redaction legend**
  (`sanitize::kRedactionLegend`) whenever `clean_privacy` rewrites personal data
  (`HOME`, `USER`, `HOSTNAME`, `IP_ADDRESS`, `MAC_ADDRESS`, `EMAIL_ADDRESS`,
  `PHONE_NUMBER`, `SSN`). It is a one-line header, so it sits directly above the
  first redacted block with no blank line between them.
- Tools such as `tse`, `tse.rigor` and `tse.times` and the `--num`/`--numbered`
  options are specific to this dispatcher; the shared help helpers standardise
  the usage lines across tools.

When changing output, prefer the shared helpers (`file_usage_help`,
`file_options_help`) and keep the wording consistent across tools.

## Rendering text

- Prefer a raw string literal (`R"PROMPT(...)PROMPT"`) for multi-line prose and
  `std::format` for interpolation.
- The usage lines and the shared `--head`/`--num` options come from
  `file_usage_help` / `file_options_help` (`runtime/args.hpp`); don't re-type them.
- `new` (`new.cpp`) generates a new native tool and embeds the SDK headers
  plus `fix.cpp` as assets. Those snapshots are baked in at build time from
  `PROMPT_ASSETS` in `CMakeLists.txt` (add a header there when the guidance
  should include it); keep `new.cpp`'s guidance text in sync with the helpers.
