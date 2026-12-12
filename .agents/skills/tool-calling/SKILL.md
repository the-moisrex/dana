---
name: tool-calling
description: Dana's tool-calling harness — typed tool schemas, schema::parse, the .tools catalog, .tools.run, the toolcall/DSML extractors, the canonical call/result contract, the shared executor, native API vs text chat transports, sessions/transcript, the policy engine, compaction, and the MCP/ACP external protocols.
---

# Tool calling and the harness

Companion skills: `agentic-chains`, `agents`, `completion`, `runtime-helpers`,
`sinks`, `prompt-development`.

A prompt can describe itself as a typed *tool* — the shape an agent reads before
composing a chain — and, when it does, it is also **callable**: a model's JSON
tool call is parsed into that prompt's argv and run. There is one registry, not
two: the declaration is `prompt_descriptor::input` (`std::optional<schema::input>`),
set with `.input = schema::make_input({...}, {...})` on the same `DANA_PROMPT`
descriptor that registers the prompt.

The harness has **two transports and one contract**. API providers (`ai.*`) use
native structured `tool_calls`; web/browser providers (`chat.*`) and API models
without tool support use the text protocol (fenced JSON, DSML markup, a compact
`### Tool:` result). Both resolve to the same `tool_call::call`, go through the
same `tool_exec::execute`, and produce the same `tool_result`. The transport
only changes how a call arrives and how a result is serialized.

---

# Part I — The tool contract

## 1. One declaration

A `schema::input` is typed `parameter`s (name, description, `type`
boolean/string/integer, `takes_value`, `repeatable`, a value placeholder,
optional `enum_values`, an optional short `alias`, and a `flag_prefix` — `--` by
default, `+` for a mode toggle) and required/variadic `operand`s. Build it with
the factories — `bool_flag`, `str_flag`, `int_flag`, `enum_flag`, `multi_flag`,
`mode_flag` (a `+name` toggle, e.g. clang-tidy's `+fix`), `argument`
`(name, description, required, variadic)` and `make_input(parameters, operands)`
— which set the fields explicitly. The tool's name and description are the
descriptor's `.name` and `.tool_summary` (falling back to `.summary`), so the
schema never repeats them. Write it inline as
`.input = schema::make_input({...}, {...})`; the registration variable needs the
`bugprone-throwing-static-initialization` / `cert-err58-cpp` NOLINT because
building the vectors can allocate.

## 2. A schema is optional — but only a declared one is executable

A prompt with no declaration is described by `from_help(help)`, a best-effort
parse of its own `Options:` block (the flag spellings left of the two-space
column, `-i,` as the short alias, a trailing `N`/`MODE`/`<file>` as the value
placeholder and the integer/string basis). That fallback is **catalog-only**:
`.tools` uses it so every prompt is described, but `schema::parse` is never run
against it, so a guessed flag can never become an execution contract.

## 3. The execution contract

`schema::parse(input, json)` (`runtime/tool_call.cpp`, declared in
`runtime/tool_call.hpp` so `schema.hpp` stays JSON-free) turns an `input` object
into argv: flags first (a `true` boolean emits its flag, a `false` one is
omitted, a repeatable flag takes an array, an enum value is checked; the
spelling uses the parameter's `flag_prefix`, so a `mode_flag` emits `+fix`), then
operands in declared order (variadic takes an array; operand keys are exposed
lower-cased and marked `x-positional`). An unknown key, a missing required
parameter/operand, a wrong type or a bad enum throws `usage_error`. A flag
`.tools` advertises must parse here, and an unadvertised input is rejected. The
parser is deliberately lenient about the *shape* a model sends: a scalar is
accepted for a variadic operand or a repeatable flag (treated as a one-element
list), and a one-element array is accepted for a scalar operand, so the model is
not forced to wrap a single file/command.

**`json_blob`** is the escape hatch for nested JSON while keeping the CLI schema
as the execution contract: `schema.hpp` stays JSON-free and the subschema is an
opaque `const char*`; `schema::parse` validates the value against it, then emits
`--<name> <json-string>`. `json_schema::Schema` is a strict allowlist validator
(`type`, `properties`, `required`, `items`, `enum`, `const`, `minimum`,
`maximum`, `minLength`, `maxLength`, `minItems`, `maxItems`,
`additionalProperties` boolean; annotations ignored; everything else rejected at
parse time). It keeps int64/uint64 exact, compares mixed int/float exactly, and
counts `minLength`/`maxLength` in Unicode code points. `output_schema` on a
descriptor is parsed/compiled once at registry finalization; execution only reads
the cache. Whatever the provider is told is acceptable must also be accepted by
`schema::parse` (the alignment invariant, tested for every parameter kind).

## 4. Renderers and completion

`to_json`/`schema::to_json_value` emits one flat JSON-Schema object
(`input.properties` keyed by name, each with an `x-flag` carrying the full
spelling including its `+`/`--` prefix, operands with `x-positional`, a
`required` array). `input_to_json` is the **canonical, model-visible** schema
(no `x-*` mapping metadata) that provider adapters serialize from.
`to_markdown` and `render_options` render the human/AI form (`### name`, the
summary, an `Options:` block). `complete(tool, request, out)` is the
schema-derived completion callback — flags from every parameter plus an
`enum_flag`'s values (used by `.glob`/`.grep`, whose `complete_fn` is a thin
`schema::complete(*find_prompt(name)->input, req, os)`).

## 5. `.tools` — the catalog face

`.tools [--category …] [--only NAME,…] [--exclude NAME,…] [--compact] [--for human|chat] [--format markdown|json|names]`
(`prompts/tools.cpp`) walks `get_all_prompts()` (plus dynamic MCP tools),
keeps each prompt's declared schema or derives one with `from_help`, filters by
`prompt_category` (derived from the name by `category_for`; `core`, `ai`,
`history`, `catalog`, `code`, `git`, `tse`, `other`, `mcp`), orders the prompts
with `prompt_descriptor_less`, and prints markdown (default), one
`name [category] summary` line per prompt (`--compact`), a JSON array
(`--format json`) or the bare names. `--for chat` emits the calling protocol plus
the JSON catalog of the **callable** tools only (those with a declared schema),
dumped on one compact line (no indentation — it is machine-facing; a human
`--format json` preview stays pretty-printed), and the protocol tells the model
to batch every independent call into one answer — preferably as one
`{"calls": [...]}` block, where a later item may omit `tool` and `path`/`file`
to reuse the previous call's — so a chat turn does not cost a round trip per
call. It also points at line-based `edit` (`line`/`end`/`new`, optional
`expect`) so a model can change a few lines without repeating the old text.
`--only`/`--exclude` narrow the catalog by prompt name (the agent loop uses them
to advertise a short, task-specific list). The catalog is sent **once per
session**; a resumed session gets only a compact `## Tools (updated)` block when
the catalog fingerprint changes.

## 6. `.tools.run` — the text-mode sink

`.tools.run` (`prompts/tools_run.cpp`) closes the text loop. It extracts the
calls from the accumulated context with `tool_call::extract` (a fenced ```json
block, a bare JSON document, a top-level array, or a `{"calls": [...]}` batch;
only objects with a `tool` key — or items under `calls` — count, so ordinary
code samples are ignored), resolves each name with `to_argv`
(`find_prompt` + `schema::parse`), and runs each through `tool_exec::execute`
(the same path as the agent loop) — policy, truncation, output validation and
all. It appends a compact `### Tool: <name>` block (`tool_call::format_result`)
to the context: no input echo and no `Status: ok` line, because it is replayed
on every later turn; a failure marks the heading
(`### Tool: edit (failed, exit 1)`). Every call in the answer runs, in order, so
batching several calls costs one turn. `extract` also accepts the envelope shapes
models actually emit: parameters under `input`, `arguments` or `parameters`, a
JSON string holding the object, or flat beside `tool` (the transcript's
`{"tool": "cli", "command": …}`). `--print` previews the resolved commands,
`--list` inventories the calls on stderr and keeps the context, `--json` emits
`{tool, input, ok, exit, output}` records, `--yes` turns policy asks into
allows, and `--on-call-error abort|continue` (default `continue`) decides whether
a failed call stops the chain. No calls in the context is not an error: the sink
notes it on stderr and leaves the context unchanged, so a plain answer still
flows on. The flow is
`prompt .note "…" .tools --for chat .chat.dseek .tools.run .ai.reply`.

## 7. Inline tool markup

`tool_call::extract` also reads the markup DeepSeek (and Anthropic-style
prompts) emit as text instead of structured `tool_calls`:

```text
<｜126｜ calls>
<｜126｜ invoke name="cli">
<｜126｜ parameter name="command" string="false">["git", "status"]</｜126｜ parameter>
</｜126｜ invoke>
</｜126｜ calls>
```

`parse_dsml` normalises any `｜…｜` wrapper (and the bare `126`/`DSML` token)
between `<`/`</` and the tag name, so the V4.1 spaced form, the V4
`<126tool_calls>` form and a plain `<invoke>` all parse. A parameter with
`string="true"` is raw text; every other value is JSON (with a repair for the
fused `name="x": value}` shape a model occasionally emits), so an array
parameter reaches a variadic operand like `cli`'s `COMMAND` intact. The parser
requires a wrapper or at least one `<parameter`, so prose that merely shows an
`<invoke>` example is not a call. It runs after the bare-JSON attempt and before
fenced-block scanning, so `.tools.run`, `.ai.<provider>.<agent>` and the `toolcall` extractor
all accept the markup unchanged.

## 8. The `toolcall` extractor

`extract/toolcall.cpp` exposes the same calls to `.extract toolcall` /
`.each toolcall … .end` (one item per call, its text the `input` object), so the
extractor grammar and the sink never disagree about what a call is.

## 9. The opencode ports

`prompt glob` (`prompts/glob.cpp`) lists files matching a glob
(`rg --files -g PATTERN`, `find` fallback; `--path DIR`, `--head N`),
`prompt grep` (`prompts/grep.cpp`) searches file contents (`rg -n` with
`--include`/`-i`/`--max`, `grep -rnI` fallback; `PATTERN [PATH]`, `--head N`),
`prompt read` reads a file/directory with numbered lines, and `files`, `cli`,
`run`, `edit` and `write` declare their own schemas too. Each derives its
`Options:` help and completion from the declaration. `edit` takes the `path`
operand plus `old`/`new`/`old-file`/`new-file`/`all`/`diff`/`dry-run`/`head`;
`write` takes the `file` operand plus `--content TEXT`, which writes exactly
that text instead of the chain context — necessary because a tool call runs in a
child prompt whose context starts empty.

---

# Part II — The harness

## 10. Canonical call (`runtime/tool_call.hpp`)

`call` extends the original `{name, input, block}` with identity and origin:

```cpp
enum struct call_source : unsigned char {
    native, text_json, text_dsml, text_fence, tools_run,
};

struct call {
    std::string    name;
    nlohmann::json input;
    std::string    block;                 // the fenced body the call came from
    std::string    id;                    // provider id, or call_<turn>_<index>
    std::string    session_id;            // identity scope (empty for a chain)
    std::string    turn_id;               // assistant message/turn identity
    call_source    source = call_source::text_json;
    nlohmann::json provider_metadata;     // e.g. an Anthropic block index
};
```

A provider call id is only unique within a response, so internal identity is
`(session_id, turn_id, id)`. Keep the provider id intact for the immediate
`role: tool` message. Text calls get dense `call_<index>` ids after dedupe.
`to_argv(call)` is `find_prompt` + `schema::parse`; `describe(call)` is the
one-line progress label; `format_result(call, output, exit, ok)` is the compact
`### Tool:` block.

## 11. Canonical result (`runtime/tool_result.hpp`)

`tool_result` is a **pure aggregate** (no member functions); its predicates are
free functions `dana::ok(result)` and `dana::running(result)`.

```cpp
enum struct error_kind : unsigned char {
    none, invalid_arguments, unknown_tool, permission_denied, cancelled,
    timeout, transient_failure, invalid_structured_output,
    resource_exhausted, internal_error, unavailable,
};
enum struct execution_state : unsigned char { completed, running };

struct tool_result {
    execution_state state = execution_state::completed;
    std::optional<nlohmann::json> value;   // nullopt / json(null) / json(value)
    std::string    content;                // model-facing text
    nlohmann::json metadata;
    error_kind     error = error_kind::none;
    std::string    error_message;
    std::string    call_id;
    std::string    name;
    int            exit_code = 0;
};
```

`ok == (error == error_kind::none)`; never infer success from a metadata key.
The three-way `optional` distinguishes "no structured value" from "the value is
JSON null" from "the value is JSON". Error mapping: `usage_error` from
`schema::parse`/unknown tool → `invalid_arguments`/`unknown_tool`; policy
denial/cancel → `permission_denied`/`cancelled`; `prompt_error` →
`internal_error` unless a timeout/transient marker; an output-schema miss →
`invalid_structured_output`; a tool hidden by `tool_available_fn` →
`unavailable`.

## 12. Registry extensions (`runtime/prompt_registry.hpp`, append only)

Appended after `.input`: `output_schema` (JSON Schema literal),
`compiled_output_schema` (filled by the registry), `idempotent`,
`parallel_safe`, `background`, `pinned`, `tool_summary_fn`,
`tool_available_fn`, `remote_input_schema_json`, `remote_exec_fn`, and
`category`. Defaults are safe: sequential, non-idempotent, non-background,
non-pinned. `tool_summary_fn` falls back to `tool_summary`, then `summary`.
`tool_available_fn` affects the catalog and yields `unavailable` at execution; it
does **not** authorize. `pinned` bypasses ordinary automatic catalog omission,
never explicit exclusion, unavailability, or a hard security restriction.
`register_dynamic_prompt`/`clear_dynamic_prompts`/`get_dynamic_prompts` hold
runtime-discovered tools (MCP) beside the fixed registry; `find_prompt` searches
both.

## 13. Catalog context and snapshot

`catalog_context { std::string session_id; std::string workspace; facts const* prior; }`
owns its strings; `prior` is a borrowed pointer whose lifetime the caller owns.
`tool_extra`/`tool_exclude` facts (newline-separated) replace the old bespoke
clang-tidy check: `.clang-tidy` publishes `tool_extra=clang-tidy`, and the
clang-tidy/nolint descriptors declare `tool_available_fn` so the catalog and the
executor agree.

`runtime/catalog_snapshot.*` freezes the advertised tools (name + canonical
input-schema fingerprint) for one turn. Validation is deliberately **one-sided**:
a tool that *was* advertised but is now gone or changed is `unavailable`; a tool
that was never advertised is not rejected here. Catalog omission is not
authorization, so a direct call to a hidden tool still goes through policy.

## 14. The executor (`runtime/tool_exec.hpp`)

`execute(current, call, ctx, opts)` is the single per-call path. Order:

1. Resolve the descriptor (`find_prompt`); missing → `unknown_tool`.
2. Availability (`tool_available_fn`; remote tools) → `unavailable`.
3. Validate arguments against `input` (including `json_blob` subschemas) →
   `invalid_arguments`.
4. `schema::parse` → argv (or forward raw JSON for a remote tool).
5. Policy (`policy::engine::evaluate_tool`) → `permission_denied`/`cancelled`.
   Read-only tools reach `allow` through this same policy path; there is no
   unprotected bypass route.
6. Background requested → `unavailable` (jobs are deferred).
7. Execute via `run_sub_prompt` in-process (or `remote_exec_fn` for MCP).
8. If `output_schema` and `validate_output`: parse stdout as JSON, validate →
   `invalid_structured_output` on failure.
9. Build `tool_result`.

`run_options` carries `yes`, `background`, `validate_output`,
`max_content_bytes` (default 64 KiB), the shared `policy::engine* engine` (one
per turn, so `[a]lways`/`[d]eny` answers persist), and the turn's
`catalog_snapshot const* snapshot`.

`run(current, text, options)` is the text-mode wrapper: extract → `run_calls` →
fold into compact blocks. `run_calls` takes an already-extracted batch so the
native transport does not re-serialize a provider's calls into text and
re-parse them. The text `options` also carry `abort_on_error`, `json`,
`max_calls`, and the `guard` hook (the agent loop uses it for the
read-before-edit check). A policy deny or a cancelled approval always aborts,
whatever `abort_on_error` says.

**Shared orchestration.** Both transports feed one orchestration step that keeps
duplicate detection, the call budget (`max_calls_per_turn`), the
read-before-edit guard, clang-tidy recheck/`--verify`, and the `guard` hook on
the native path too. The native path must not call `execute` directly and skip
these.

## 15. Native transport (API providers)

- `provider_info::native_tools` is the capability; `openai_compat` sets it.
- `open_options` carries `std::vector<nlohmann::json> tools` (OpenAI-style
  function tools) and `tool_choice`.
- `turn_result.calls` (`std::vector<native_call> {id, name, arguments}`) is the
  executable channel. `native_call::arguments` is parsed JSON; a malformed
  argument string is a protocol error, never a call.
- `conversation::append_tool_results(std::vector<tool_result_message>{call_id,
  content})` appends `{role: "tool", tool_call_id, content}`.
- `openai_compat` attaches `tools` to the request, accumulates
  `delta.tool_calls` by `index` (never by vector position), and only returns
  calls after a valid terminal signal with every call complete. **Stream EOF
  alone never dispatches tools; a malformed/incomplete native response is a
  protocol error, never a text-fallback opportunity.** The error string is
  `"native tool calls were incomplete (no terminal signal)"` (deliberately
  non-transient).
- Site tools stay distinct: `event_kind::tool_call` / `turn_result.used_site_tools`
  mean "a tool the *site* ran"; they are not the executable Dana contract.
- One adapter for the `openai_compat` family; add another only for a genuinely
  different wire format.

## 16. Text transport and token economy

Chat providers keep `.tools --for chat`, `tool_call::extract`, DSML and fenced
JSON. Text calls get stable dense ids; results are compact `### Tool:` blocks
with no input echo. The catalog is sent once per browser-chat session, and only
a compact `## Tools (updated)` block when the fingerprint changes. The site's
own history is opaque: Dana cannot edit, reconstruct, or compact it, so it
minimizes what *it* adds.

Shared rules: `max_calls_per_turn`, `tool_head_lines`, `tool_max_bytes` stay;
`max_turns` is transport-specific (25 for web/chat, unlimited for native API,
where compaction bounds the loop; `0` means unlimited and an explicit value
always wins); tool result `content` is bounded with an explicit truncation
note; structured `value` stays out of the model context unless the contract says
to show it; a duplicate/retried call id is not re-executed and not re-sent.

## 17. Transcript and sessions (`ai/transcript.*`)

API providers keep a canonical OpenAI-style array:

```text
{role: "user",      content: "..."}
{role: "assistant", content: "...", tool_calls: [{id, type, function}]}
{role: "tool",      tool_call_id: "...", content: "..."}
```

Web providers keep `{role, text}` and the opaque site `conversation_id`. The
structured array is persisted in `conversation_record.messages`; web sessions
keep it empty and replay `history`. `ai/transcript` provides:

- `is_structured(messages)` — accept a durable transcript, reject a
  malformed/legacy blob.
- `repair(messages)` — append a synthetic `role: tool` result for every
  unanswered call id of an interrupted assistant `tool_calls` message, so the
  turn is valid again and the call is not re-executed.
- `trim(messages, max)` — keep at most `max` trailing messages without
  orphaning a tool result.
- `answered_call_ids(messages)` — ids already answered.

`conversation::is_answered` guards the native loop; an already-answered id gets
a synthetic "already answered earlier; not re-executed" result so the current
assistant message stays valid. Old `{role, text}` records still load (migration
is additive). `kMaxMessages = 60`. Do **not** promise exactly-once execution: a
crash after an external side effect but before its result is persisted leaves an
ambiguous outcome; rely on explicit `idempotent` declarations, not call-id
deduplication alone.

## 18. Policy engine (`runtime/policy.*`)

The engine is tri-state (`allow`/`ask`/`deny`), matches program+args, and
preserves specificity/source precedence: most-specific rule wins; `deny` wins a
specificity tie; a higher source wins a remaining tie. Sources:
`PROMPT_POLICY_ALLOW/DENY` env (3) > `<git-root>/.prompt/policy` (2) >
`$XDG_CONFIG_HOME/prompt/policy` (1) > built-ins (0). Above all of those sits a
compiled-in **hard-restriction** tier (sudo, su, dd, mkfs*, shutdown, …) that no
user rule, higher source, or specificity can override; `evaluate` reports it with
`hard = true`.

`engine::decision` carries provenance (matched program/args/source/hard).
`evaluate(argv)` and `evaluate_tool(name, argv)` are the entry points;
`evaluate_tool` unwraps a plain `cli` command so the built-in read-only
allowlist applies. `rules()` feeds `policy.list`; `reset_user_policy()` writes a
fresh empty policy through a `0600`, `O_NOFOLLOW` temporary and an atomic
rename. `add_session_rule(verdict, program, args)` records a connection-scoped
allow (ACP uses it for an `allow_always` permission answer). `--yes` turns asks
into allows and never overrides a deny. `edit`/`write` are scoped to the git
root; read-only inspection commands are allowed by built-ins. Every origin
(native, text, `.tools.run`, child, MCP, ACP) goes through the same check.

## 19. Compaction (`ai/compaction.*`)

`conversation::compact_context()` runs before every send. The budget is
model-aware (`context_tokens`, `reserved_completion`, `safety_margin`,
`fixed_tokens`); `context_tokens == 0` disables it. The estimator is
deliberately conservative (one token per three bytes, rounded up, plus one);
callers keep a margin. `max_content_bytes`/`max_history` are not token budgets.

- **API:** keep whole units from the end. A unit is a user message, a plain
  assistant message, or an assistant `tool_calls` message plus **all** its
  `tool` results. Units are never split; a result is never orphaned.
- **Chat:** keep the trailing `### Tool:` blocks that fit and replace older ones
  with one summary block; non-tool prose is never touched.
- **LLM summarization:** `compaction::options::summarize` is an optional
  callback. When the transcript is over budget, the units that would be dropped
  are handed to it and replaced by one summary message/block. An empty result
  (or an exception) falls back to the deterministic drop-with-marker path.
  `.ai.<provider>.<agent>` and ACP wire it for native sessions via `ai::make_summarizer`,
  which opens a throwaway conversation on the same provider/model (no tools).
- Focal paths (`keys::focus`, `path` or `path:line`) pin a result and are never
  compressed. `compress/` runs over fenced code in kept tool results.
- Never truncate a structured value and then validate it as if complete.

---

# Part III — External protocols

MCP and ACP are complementary but different protocols; do not conflate them.
Both are external interoperability projects, not prerequisites for native
provider tools.

## 20. MCP — external tool integration

- **Server:** `prompt --mcp-server [--yes]` exposes the registry over stdio.
  Newline-delimited JSON-RPC 2.0; `initialize`, `ping`, `tools/list` (every
  prompt with an input schema, plus discovered tools), `tools/call`, which
  builds a `tool_call::call` and dispatches through `tool_exec::execute`. One
  policy engine per session so `[a]lways` persists. A stdio server has no
  terminal, so an ask without `--yes` fails cleanly instead of reading the
  protocol stream.
- **Client:** `mcp/client.*` connects over the reusable LSP byte transport,
  initializes, lists tools, and forwards calls. Discovered tools register as
  `<server>__<tool>` dynamic descriptors (remote JSON Schema +
  `remote_exec_fn`), so `.tools` advertises them and `find_prompt` finds them
  without a bypass route. `tool_exec::execute` authorizes the namespaced name
  (plus `key=value` arguments) before the remote request, then
  truncates/validates the result like any other tool.
- **Config:** `<git-root>/.prompt/mcp.json` then
  `$XDG_CONFIG_HOME/prompt/mcp.json` (project wins a name clash), with
  `{"servers": {"name": {"command": [...], "env": {...}, "cwd": "..."}}}`.
- **Prompt:** `.mcp connect [SERVER...]`, `.mcp list`, `.mcp call TOOL [JSON]`
  (the last goes through the executor/policy).
- `.ai.<provider>.<agent> --mcp` / `--mcp-server NAME` connect before the catalog is built.

## 21. ACP — agent/editor integration

- **Protocol** (`acp/protocol.*`): newline-delimited JSON-RPC 2.0, ACP integer
  `protocolVersion = 1`, ACP error codes (`-32800` cancelled, `-32000` auth
  required, `-32002` resource not found, …), content blocks (`text`,
  `resource_link`), `prompt_text`, and the `session/update` variants
  (`agent_message_chunk`, `agent_thought_chunk`, `tool_call`,
  `tool_call_update`).
- **Sessions** (`acp/session.*`): durable records under
  `$XDG_STATE_HOME/prompt/acp/<id>.json` (atomic temp + rename), holding the
  transcript, replay history, provider/model, catalog fingerprint and
  timestamps. `valid_session_id` rejects path separators.
- **Agent** (`acp/agent.*`): `prompt --acp-agent [--yes] [--provider NAME]
  [--max-turns N] [--max-content-bytes N] [--echo] [-- PROVIDER-ARGS…]`.
  `initialize`, `session/new`, `session/load`, `session/resume`,
  `session/close`, `session/prompt`, `session/cancel`, and
  `session/request_permission` for a policy `ask`. Turns run through the same
  `agents::run_loop` / `ai::run_turn` / `tool_exec::execute` path as
  `.ai.<provider>.<agent>`; native providers get structured tools, chat providers the text
  catalog. One `policy::engine` per connection; an `allow_always` decision is
  recorded with `add_session_rule` scoped to the exact tool argv, `allow_once`
  is not persisted. `--echo` is a protocol-only mode for tests/debugging.
- **Client** (`acp/client.*`): stdio client over the LSP transport; negotiates
  capabilities, creates/loads/resumes sessions, streams updates, and answers a
  remote `session/request_permission` from the **local** policy engine
  (`allow_once`/`reject_once`), so a remote agent cannot widen what this machine
  allows.
- **Prompt:** `.acp list` and `.acp run AGENT [--cwd DIR] [--session ID] TEXT…`,
  configured via `<git-root>/.prompt/acp.json` then
  `$XDG_CONFIG_HOME/prompt/acp.json`
  (`{"agents": {"name": {"command": [...], "env": {...}, "cwd": "..."}}}`).

---

# Part IV — Principles, decisions, roadmap

## 22. Design principles

1. **Two transports, one contract.** Native API and text chat produce the same
   `call` and consume the same `tool_result`.
2. **One registry, one executor.** The prompt registry is the tool registry;
   every origin resolves, validates, authorizes and executes through the same
   function.
3. **Typed results, typed errors.** `ok == (error == error_kind::none)`; never
   infer from metadata.
4. **Token economy is a requirement.** API mode uses structured tool messages;
   chat mode sends compact results only. Truncation and compaction are designed
   in.
5. **Visibility ≠ availability ≠ authorization.** Catalog filtering is a token
   optimization; authorization is a security boundary.
6. **Safe defaults.** Sequential, non-idempotent, non-background, non-pinned
   unless a tool opts in.
7. **Mode-aware transcript.** API providers get structured entries; web
   providers keep text and opaque site history. Never pretend they are the same.
8. **Keep CLI-shaped tools.** Dana's tools are prompts; the CLI schema is the
   execution contract. `json_blob` is the escape hatch, not a replacement.
9. **Evidence over speculation.** Do not assume a provider/API shape; record
   fixtures or cite the source.
10. **No arbitrary C++ after `fork()`.** Background work must re-enter through a
    defined worker protocol or `exec`.

## 23. Decisions and rejected ideas

Adopted from the earlier design work: one registry/executor; typed results and
errors; visibility ≠ availability ≠ authorization; safe defaults; streaming
accumulation keyed by stream identity; canonical transcript with call ids;
structured output validation; `json_blob`; a strict JSON-Schema allowlist;
`--yes` only bypasses asks; no arbitrary C++ after `fork()`; audit before code;
defer parallel execution.

Adapted: `tool_result` built on Dana's existing `tool_exec`/exception types;
`catalog_context` with owned strings and a documented borrowed `prior`;
descriptor fields append-only; **one** native adapter for the `openai_compat`
family (every `*-api` variant shares it — do not write one adapter per
provider); canonical transcript coexists with opaque web history; `execute` is
a thin layer over `run_sub_prompt`; jobs are spec-first and deferred.

Rejected or deferred: a second set of types duplicating `tool_call::call` /
`schema::input` / `tool_exec`; a `format` enum on `tool_result` (the
three-way `optional` already distinguishes absent/null/value); a
`native_tool_provider` with four virtuals and a "still streaming" sentinel (the
adapter owns its accumulator); the elaborate supervisor/pidfd/capability job
design as phase 1; parallel execution, a CodeMode worker, an automation daemon,
image/machine/artifacts.

Specific factual corrections that must not be reintroduced: native tool calls
were already *parsed* (display-only) by `openai_compat`/`grok`/`claude`; the
missing work was advertising, accumulation, execution and tool-result messages.
`schema.hpp` is deliberately JSON-free. Policy already had a persistent store.
Session history was `{role, text}` only. Facts do not cross `fork`/`exec`.

## 24. Out of scope (follow-on roadmap)

These are separate projects with their own specs; do not implement or design
them as part of tool calling:

- Durable background jobs (spec first; capability secrets; supervisor; worker
  re-entry; no fork-then-run-C++; completion-race-free terminal-state ownership).
- Structured child agents (depends on jobs + sessions + output schemas).
- Parallel execution (resource declarations + safe workers; default sequential).
- CodeMode worker (Dana has no in-process script runtime).
- Automation daemon, image generation, machine/SSH, artifacts.

---

# Part V — Working on it

## 25. File map

| Area | Files |
| --- | --- |
| Schema / declaration | `runtime/schema.{hpp,cpp}` |
| Canonical call, extract, argv, format | `runtime/tool_call.{hpp,cpp}` |
| Canonical result | `runtime/tool_result.{hpp,cpp}` |
| Strict JSON Schema | `runtime/json_schema.{hpp,cpp}` |
| Catalog context / snapshot | `runtime/catalog_context.hpp`, `runtime/catalog_snapshot.{hpp,cpp}` |
| Executor | `runtime/tool_exec.{hpp,cpp}` |
| Registry / descriptors | `runtime/prompt_registry.{hpp,cpp}` |
| Policy | `runtime/policy.{hpp,cpp}`, `prompts/policy.cpp` |
| Transcript / sessions | `ai/transcript.{hpp,cpp}`, `ai/state.cpp`, `ai/sink_session.*` |
| Compaction | `ai/compaction.{hpp,cpp}` |
| Native transport | `ai/providers/provider.hpp`, `ai/providers/openai_compat.*`, `ai/cli.hpp` |
| Agent loop | `agents/turn_loop.{hpp,cpp}`, `agents/standard.{hpp,cpp}`, `prompts/ai.cpp` |
| Catalog / sink | `prompts/tools.cpp`, `prompts/tools_run.cpp` |
| MCP | `mcp/*`, `prompts/mcp.cpp` |
| ACP | `acp/*`, `prompts/acp.cpp` |

## 26. Testing

- **Unit:** `test_schema` (factories, renderers, `from_help`, completion),
  `test_tool_call` (parse/extract/format/argv), `test_tool_result`,
  `test_json_schema` (adversarial keywords, precision, code-point lengths,
  depth/size), the `json_blob` alignment test, `test_policy` (precedence, hard
  tier, provenance), `test_catalog_snapshot`, `test_transcript`,
  `test_compaction`, `test_mcp_protocol`, `test_acp_protocol`.
- **Provider:** recorded fixtures for `openai_compat` (single/multiple/
  interleaved/malformed/incomplete/round-trip).
- **Integration:** `test_ai_native` (native loop + resume), `test_catalog`,
  `test_mcp`, `test_acp`, plus the existing `.tools --for chat` / `.tools.run` /
  DSML / policy coverage.
- **Regression:** every existing test passes after every change; run the
  `AGENTS.md` build/test/format/tidy commands.
- **Token tests:** API mode does not duplicate call text; chat mode sends only
  compact results; truncation notes are present.

## 27. Developer guide: registering a tool

A tool is still one `DANA_PROMPT` in `prompts/<name>.cpp`:

```cpp
DANA_PROMPT(
  {.name           = "read",
   .summary        = "...",
   .tool_summary   = "...",              // model-facing
   .execute_fn     = &execute_read,
   .render_help_fn = &render_help_read,
   .input          = schema::make_input(
     {schema::int_flag("offset", "..."), schema::bool_flag("num", "...")},
     {schema::argument("FILE", "...", true, true)}),
   .output_schema  = R"({"type":"object","properties":{"text":{"type":"string"}},"required":["text"]})",
   .idempotent     = true,
   .parallel_safe  = true,
   .pinned         = true});
```

Rules:

- Declare `.input` to be callable; without it the prompt is catalog-only.
- Use `json_blob` for nested data; keep the CLI contract.
- Declare `.output_schema` only if the tool emits JSON on stdout.
- Set `idempotent`/`parallel_safe` only when true.
- Use `pinned` sparingly (core read/write/edit/grep/glob/files); it is not an
  authorization override.
- Availability/summary callbacks only when context genuinely changes them.
- Register a remote/MCP tool with `register_dynamic_prompt` and a
  `remote_exec_fn`; it then rides the same catalog, executor and policy.

## 28. `.skill.gen`

`.skill.gen` (`prompts/skill_gen.cpp`) builds on the same save-hint machinery as
`.delegate`: it turns a task (an argument or stdin) into a request for a
`SKILL.md`, appends the loader's format and an output contract, publishes
`keys::expect = code:markdown` (plus `save.stem=field:filename` when a later
`.save` wants a name) and sets the `keys::save_kind = "skill"` fact. A nameless
`.save` that sees that fact writes `$XDG_DATA_HOME/agents/skills/<stem>/SKILL.md`
(the `agents` skills layout) instead of the working directory; an explicit
`FILE`/`DIR` still wins. Flow:
`prompt .skill.gen "<task>" .chat.dseek .extract .save`.
