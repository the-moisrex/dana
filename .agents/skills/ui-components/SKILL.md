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
ui/base.hpp                 severity/align, action traits, sink, `to_wire`, `emit`
ui/components/markdown.hpp  markdown
ui/components/alert.hpp     alert
ui/components/table.hpp     table (+ column/cell)
ui/components/notification.hpp  notification
ui/components/question.hpp  question (+ option/item/answer)
ui/component.hpp            umbrella: includes all components, defines `make_emitted`
```

Each component owns its struct, its fallback `fields<T>` specializations, its
`render_text` overload, and (for UI-only kinds) its `is_ui_only_v` specialization.
Shared infrastructure lives in `ui/base.hpp`; include `ui/component.hpp` for the
full set plus `make_emitted`.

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
  `notification`, `question`.
- `question::answer` and similar payload structs are ordinary aggregates.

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
3. UI-only components (`notification`, `question`) skip the text emission when a
   rich sink is installed; without a sink (CLI) they still render as text.

A yielded component is erased into `ui::emitted_component` (`text`, `dispatch`,
`ui_only`) by `make_emitted`.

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

`actions` is omitted when empty.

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
- Persistence: `session_state::emit_component` appends a `kind: "component"`
  timeline entry with `data` only (actions stripped). `session/load` replays
  those as display-only component updates.

## TUI handling

- `tui/acp/client.{hpp,cpp}` parses `component` updates and exposes
  `send_action(session, token, payload)`.
- `tui/app/events.cpp` renders UI-only kinds via
  `detail::component_text(kind, data)`; data components (`markdown`, `table`,
  `alert`) already arrive as text through `chain_output`, so they are ignored
  here to avoid duplication.
- `table::render_text` emits tab-separated rows (header first) so the TUI's
  `render_output` recognizes and renders them as a table instead of Markdown
  prose.
- `tui/app/sessions.cpp` renders persisted `component` timeline entries the same
  way on session reload.
- `tui/app/detail/formatting.{hpp,cpp}` owns the shared plain-text renderer for
  `notification` and `question`.

## Adding a component or action

1. Add the aggregate (or callback field) in `ui/components/<name>.hpp` (or a
   tool-local aggregate payload).
2. Add `render_text` for a new component type; add `is_ui_only_v` specialization
   only if it should not produce text when a rich sink is present.
3. Add fallback `fields<T>` specializations for the new type and any nested
   aggregate payload if Clang must compile it.
4. If the new type lives in a TU that should use reflection, add that TU to the
   CMake `-freflection` source list.
5. Add a TUI rendering branch in `detail::component_text` if the component is
   UI-only.
6. Cover it in `tests/unit/test_ui.cpp` (codec, wire, action payload) and, for
   protocol shape, `tests/unit/test_acp_protocol.cpp`.

## Tests

```bash
cmake --preset dev-tests && cmake --build --preset dev-tests -j 8
./build-debug-tests/tests/test_ui
./build-debug-tests/tests/test_acp_protocol
ctest --test-dir build-debug-tests -R '^acp$' --output-on-failure
clang-format --dry-run -Werror ui/*.hpp ui/components/*.hpp runtime/co_task.hpp acp/protocol.* acp/agent.cpp \
  tui/acp/client.* tui/app/events.cpp tui/app/sessions.cpp \
  tui/app/detail/formatting.* tools/list.cpp tests/unit/test_ui.cpp
```

For Clang fallback verification without a full build, syntax-check a TU with
`clang++ -std=gnu++26` and without `-freflection`; it must compile through the
`fields<T>` path.
