---
name: ui-components
description: The transport-agnostic UI component layer under ui/ — plain aggregate components with typed callback actions, JSON codecs, GCC 16 reflection with a Clang fallback, co_yield dispatch, ACP component/action wire protocol, and TUI rendering.
---

# UI components — `ui/`

Tools and agents can `co_yield` a plain aggregate component instead of (or in
addition to) text. The runtime renders the component to text for the normal
output/model pipeline and, when a rich UI sink is installed (ACP/TUI), lowers it
to a wire component with opaque action tokens.

Companion skills: `chain-contract` (`basic_context` output), `sinks`,
`tool-calling` (ACP), `tui` (client/app rendering), `tool-development`
(build/lint).

## Source layout

```
ui/reflect.hpp              P2996 seam + explicit `fields<T>` fallback for Clang
ui/codec.hpp                `codec<T>`, `serializable`, encode/decode
ui/emitted.hpp              type-erased `emitted_component` (kept light for co_task)
ui/base.hpp                 severity/align/direction, action traits, sink, `to_wire`, `emit`
ui/node.hpp                 type-erased `node` child handle for nested components
ui/components/markdown.hpp  markdown
ui/components/alert.hpp     alert
ui/components/table.hpp     table (+ column/cell)
ui/components/notification.hpp  notification
ui/components/question.hpp  question (+ option/item/answer)
ui/components/box.hpp       box (direction/children/title)
ui/components/output_box.hpp  output_box (id/children/title/metadata/fold state)
ui/components/thinking.hpp  thinking (id/text/expanded)
ui/components/cli.hpp       cli (id/text/plain/folded)
ui/components/input.hpp     input (text/placeholder/focused/multiline)
ui/component.hpp            umbrella: includes all components, defines `make_emitted`
```

Each component owns its struct, its fallback `fields<T>` specializations, its
`render_text` overload, and (for UI-only kinds) its `is_ui_only_v` specialization.
Shared infrastructure lives in `ui/base.hpp`; include `ui/component.hpp` for the
full set plus `make_emitted`.

## Redesign target (in progress)

The component layer is being split into two contracts:

1. **Typed components** (authoring/server side): plain aggregates with callbacks,
   codecs, `render_text`, and `render_view`.
2. **`ui::view`** (portable presentation/document contract): a small,
   versioned, backend-neutral tree serialized to JSON for ACP and painted by
   clients. It is a document protocol, **not** a remote widget framework.

Target flow:

```text
tool -> typed component -> render_view() -> ui::view
     -> encode_view() -> ACP JSON -> decode_view() -> layout -> paint
```

Invariants:

- `ui/` never includes `tui/`.
- Clients decode `view` JSON into generic primitives only; they never decode
  component JSON into `ui::file`, `ui::table`, etc.
- Views contain no callbacks, terminal colors, or terminal widths.
- Components own presentation semantics; clients own measurement, layout,
  painting, hit testing, and transient interaction state.
- Transcript semantics (`entry_kind`, IDs, revisions) stay in the app model;
  only component-specific rendering branches leave the TUI.
- Legacy component/text rendering stays as a fallback until every live and
  persisted path emits views.

View primitives (minimal document set):

- `text` / paragraph with styled runs (`role`, composable `text_attr` bitmask,
  optional `href`), wrap modes `wrap` / `preformatted` / `inline_text`.
- `code_block` with semantic `source` + `language` (do not serialize syntax
  token runs by default; hosts may highlight).
- `stack`, `rule`, `box` (padding, border, gutter/bar, background role),
  `grid` (columns, alignment, borders/separators), `fold`, `interactive` /
  `action_ref`, and `badge` if fixtures require it.
- **No `input`, composer, overlays, focus framework, or general widget model**
  in the first migration; those stay local to TUI.

C++ model rules:

- Recursive `view` must be value-semantic: use `std::indirect<view>` or a small
  deep-copy `recursive_box<T>` for child fields (`box`, `fold`, `interactive`);
  never raw `view` members.
- `wrap_mode::inline_text` (not reserved `inline`).
- `text_attr` is a bitmask (`bold | italic`).
- Keep `style.hpp` / `view.hpp` independent of component/action machinery.

Identity and streaming:

- Distinguish entry id, component id, view node id, and action token.
- Views carry `viewVersion` and `revision`; start with `op: "replace"`.
  Design `append_text` / `replace_subtree` for later, do not implement a patch
  protocol before streaming behavior is proven.
- Action tokens are stable per `(component path, action field)` and bound
  **once** in a lowering pass; `render_view` receives resolved `action_ref`
  (`token` + static `payload`), not raw callbacks.
- Action lifetime: rebinding updates handler; removed components/session
  disposal unregister; persisted views are display-only and stale tokens render
  inactive.
- Unknown/malformed views decode to safe text fallback with limits on depth,
  nodes, text size, grid dimensions, and control characters.

Migration order (checklist):

- [ ] Phase 0: baseline snapshots, invariants, perf/streaming baselines.
- [ ] Phase 1: `ui/style.hpp`, `ui/view.hpp`, `ui/view_codec.*` (minimal
  primitives, versioned codec, C++ fixes above).
- [ ] Phase 2: TUI view host reusing/adapting `tui/ui/element`; measure/layout/
  paint; layout consumes host state; cache + viewport virtualization.
- [ ] Phase 3: one complete ACP slice (e.g. `greeting` component) with legacy
  fallback active.
- [ ] Phase 4: identity, revisions, streaming/finalization, action lifetime.
- [ ] Phase 5: Markdown migration with fixture corpus; keep legacy fallback.
- [ ] Phase 6: file/fold/action proving case; host owns disclosure indicator.
- [ ] Phase 7: tables/listings/tool output; typed output preferred; legacy
  parser isolated as `parse_legacy_output`.
- [ ] Phase 8: generic transcript rendering; keep `entry_kind` semantics.
- [ ] Phase 9: cleanup, capability negotiation, remove duplicate payloads.
- Follow-up (separate): local chrome/composer reuse of primitives.

Acceptance test for the redesign: adding a component composed of existing
primitives works in the TUI **without modifying any file under `tui/`**.

`runtime/co_task.hpp` includes `ui/component.hpp` so `co_yield component` works
from any tool coroutine. `runtime/invoke.cpp` pulls yielded components and calls
`basic_context::emit_component`. `runtime/chain_scope.hpp` carries the optional
`ui::sink*`.

## Defining a component

A component is an aggregate. Data fields must be serializable; action fields
are `std::copyable_function<void(Args...)>` (not `std::function` and not
`move_only_function` — components are copied into token tables and emitted as
`const&`).

```cpp
struct notification {
    std::string                    title;
    std::string                    body;
    severity                       level = severity::info;
    std::copyable_function<void()> on_click;
    std::copyable_function<void()> on_close;
};
```

Rules:

- No `action<>` wrapper, no component envelope, no `component_id`, no variant at
  the API surface, no `label`/`id`/`enabled`/action vectors.
- Callback payloads are guaranteed serializable by `bind_action`'s
  `static_assert((serializable<Args> && ...))`; aggregates get a generic codec.
- Built-in components live in `ui/components/`: `markdown`, `alert`, `table`,
  `notification`, `question`, `box`, `output_box`, `thinking`, `cli`, `input`.
- `question::answer` and similar payload structs are ordinary aggregates; they
  are **not** marked `is_component_v`, so `to_wire` serializes them as data.
- `is_component_v<T>` explicitly marks a type as a nested component (including
  all built-in components). `is_node_v<node>` / `is_node_vector_v` mark
  `ui::node` and `std::vector<ui::node>` child fields.
- `is_ui_only_v<T>` marks components that exist only for the rich UI and must
  not echo their text into the normal output pipeline (`notification`,
  `question`, `thinking`, `input`).

## Emitting from a tool

```cpp
#include "../ui/component.hpp"

ui::table table;
table.columns = {{.header = "Prompt"}, {.header = "Description"}};
table.rows.push_back({ui::table::cell{"list"}, ui::table::cell{"List prompts"}});
table.on_row_click = [](std::size_t row) { /* ... */ };
co_yield table;
```

`basic_context::emit_component`:

1. Renders text via `render_text` and emits it through the normal `out_event`
   pipeline (so CLI streaming, hooks, model context and persistence still work).
2. If a `ui::sink` is installed on the chain scope, dispatches the typed
   component to the sink.
3. UI-only components (`notification`, `question`, `thinking`, `input`) skip
   the text emission when a rich sink is installed; without a sink (CLI) they
   still render as text.

A yielded component is erased into `ui::emitted_component` (`text`, `dispatch`,
`ui_only`) by `make_emitted`.

## Nested components

A container component holds children as `ui::node` (or `std::vector<ui::node>`):

```cpp
struct card {
    std::string       title;
    std::vector<ui::node> children;
    std::copyable_function<void()> on_close;
};
ui::box root{
  .dir      = ui::direction::vertical,
  .children = {ui::node(ui::markdown{.text = "hello"}), ui::node(card{...})},
  .title    = "Root",
};
co_yield root;
```

`ui::node` type-erases a component behind a shared `concept_t` with `kind()`,
`ui_only()`, `text()` and `lower(sink&)`. `to_wire` recurses:

- `is_node_v<M>` / `is_node_vector_v<M>` lower each child to nested JSON.
- `is_component_v<M>` lowers a nested component value directly.
- Everything else is encoded as plain data.

Nested wire shape is `{"kind": ..., "component": ..., "actions": ...}` (the
`actions` map is omitted when empty). Actions inside nested components still
bind opaque tokens on the enclosing sink.

Container/streaming components:

- `box`: `direction` (`vertical`/`horizontal`), `children`, `title`.
- `output_box`: `id`, `children`, `title`, metadata (`agent`, `model`,
  `duration_ms`, `exit_code`), `folded`.
- `thinking`: `id`, `text`, `expanded` (UI-only).
- `cli`: `id`, `text`, `plain`, `folded`.
- `input`: `text`, `placeholder`, `focused`, `multiline` (UI-only). The TUI
  composer builds an `input` view from its live editing state.

## Reflection seam

GCC 16 implements P2996 behind `-freflection` (`__cpp_impl_reflection`).
`ui/reflect.hpp` gates on that macro:

- Reflecting compiler: `kind_of` uses `std::meta::identifier_of`, and
  `for_each_member` walks `nonstatic_data_members_of` with `template for`.
- Non-reflecting compiler (Clang 23): `fields<T>` provides `kind` and a tuple of
  `field{name, &T::member}`. `for_each_member` applies that tuple.

`kind_of<C>()` derives the wire kind from the C++ type name, so no manual kind
string is needed. On the fallback path, **every custom aggregate** used in a
non-reflected TU needs a `fields<T>` specialization. Built-in components and
their nested types (`table::column`, `table::cell`, `question::item`,
`question::option`, `question::answer`) already have fallback specializations
alongside their structs under `ui/components/`.

CMake probes reflection once (`DANA_COMPILER_HAS_REFLECTION`) and passes
`-freflection` only to TUs that instantiate reflected component types
(currently `tools/list.cpp`; unit tests get the flag when available). GCC 16
crashes when `-freflection` is combined with the PCH, so do **not** make it a
global `target_compile_options`; add new reflecting TUs to the
`set_source_files_properties(... COMPILE_OPTIONS "-freflection")` list.

## Actions and the wire model

`to_wire(value, sink)`:

- Serializes non-action fields into `data`.
- Lowers each set callback field to an opaque token via `sink::bind_action`,
  keyed by the callback field name (`on_click`, `on_submit`, `on_row_click`, …).
  Unset callbacks produce no token.

Server → client (`acp/protocol.{hpp,cpp}`):

```json
{
  "sessionUpdate": "component",
  "kind": "table",
  "component": { "columns": [], "rows": [] },
  "actions": { "on_row_click": "act_1" }
}
```

`actions` is omitted when empty. Streaming updates add optional `id` and
`append`:

```json
{
  "sessionUpdate": "component",
  "kind": "cli",
  "component": { "text": "chunk", "plain": true },
  "id": "msg_...",
  "append": true
}
```

`id` identifies a component across updates; `append: true` appends a string
`text` field and replaces other fields. The ACP agent streams `thinking` and
`cli`/`output_box` output this way; the TUI merges updates by `(kind, id)`.

Client → server:

```json
{
  "method": "session/action",
  "params": { "sessionId": "sess_...", "token": "act_1", "payload": { "row": 2 } }
}
```

- Tokens are session-owned and one-shot: `session_state` moves the handler out
  and erases the token before invoking it.
- Payload decoding is done by `bind_action`: zero args ignore the payload, one
  arg decodes directly, multiple args expect a JSON array of matching arity.
- The current ACP server loop is synchronous, so action handlers run inline in
  `handle_notification`. `co_await` request/response sugar would require async
  prompt execution and is not wired yet.
- Persistence: `session_state::emit_component` persists UI-only components
  (actions stripped) as `kind: "component"` timeline entries; data components
  already reach the timeline as `output_box`/`cli` text and are not persisted
  twice. `session/load` replays stored components as display-only updates.
- `thinking`, `cli`, `output_box` and `thinking` chunks are persisted with
  their `id` so reload collapses them into one entry.

## TUI handling

- `tui/acp/client.{hpp,cpp}` parses `component` updates (including `id`,
  `append`, `component`, `actions`) and exposes
  `send_action(session, token, payload)`.
- `tui/app/events.cpp` stores component updates as transcript entries whose
  `component` field is a `{kind, component, actions?}` node. Streaming updates
  merge by `(kind, id)`: `append` concatenates `text` and replaces other fields.
  Legacy `chain_output` / `agent_thought_chunk` parsing is retained for old
  sessions.
- `tui/app/render/transcript.cpp` recursively renders component trees:
  `markdown`, `table`, `alert`, `notification`, `question`, `input`, `box`,
  `output_box`, `cli`, `thinking`, plus a text fallback for unknown kinds.
  Fold/expand is local UI state (`entry.expanded`), not a server round trip.
- `table::render_text` emits tab-separated rows (header first) so the TUI's
  `render_output` recognizes and renders them as a table instead of Markdown
  prose.
- `tui/app/sessions.cpp` loads persisted `component` timeline entries as
  component entries on session reload.
- `tui/app/detail/formatting.{hpp,cpp}` owns the shared plain-text renderer for
  `notification` and `question`.

## Adding a component or action

1. Add the aggregate (or callback field) in `ui/components/<name>.hpp` (or a
   tool-local aggregate payload).
2. Add `render_text` for a new component type; add `render_view` returning
   `ui::view` for rich UIs (target redesign; migrate existing components as
   slices land). Add `is_ui_only_v` specialization only if it should not produce
   text when a rich sink is present.
3. Add fallback `fields<T>` specializations for the new type and any nested
   aggregate payload if Clang must compile it.
4. If the new type lives in a TU that should use reflection, add that TU to the
   CMake `-freflection` source list.
5. Add a TUI rendering branch in `tui/app/render/transcript.cpp` (and in
   `detail::component_text` if it is UI-only).
6. Cover it in `tests/unit/test_ui.cpp` (codec, wire, action payload, nested
   lowering), `tests/unit/test_acp_protocol.cpp` (protocol shape) and
   `tests/unit/tui_test_app.cpp` (rendering/streaming).

## Tests

```bash
cmake --preset dev-tests && cmake --build --preset dev-tests -j 8
./build-debug-tests/tests/test_ui
./build-debug-tests/tests/test_acp_protocol
ctest --test-dir build-debug-tests -R '^acp$' --output-on-failure
clang-format --dry-run -Werror ui/*.hpp ui/components/*.hpp runtime/co_task.hpp acp/protocol.* acp/agent.cpp \
  tui/acp/client.* tui/app/events.cpp tui/app/sessions.cpp tui/app/render/transcript.cpp \
  tui/app/detail/formatting.* tools/list.cpp tests/unit/test_ui.cpp tests/unit/tui_test_app.cpp
```

For Clang fallback verification without a full build, syntax-check a TU with
`clang++ -std=gnu++26` and without `-freflection`; it must compile through the
`fields<T>` path.
