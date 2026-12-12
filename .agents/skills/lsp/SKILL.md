---
name: lsp
description: The native LSP client behind the dana lsp.* prompts (symbols, definition, references, hover, rename, diagnostics, servers, request), the reusable broker daemon, the language-server registry and .lsp.json overrides.
---

# LSP prompts and the reusable broker

Companion skills: `prompt-development`, `chain-contract`, `runtime-helpers`.

`lsp.*` is a native C++ LSP client, not a wrapper around an editor. It speaks
JSON-RPC over stdio to a server it starts, or over a Unix socket/TCP to one that
already exists. There are no new external dependencies: the transport uses
`core/process`-style fork/exec and `nlohmann/json`.

## Prompts

| Prompt | What it does |
| --- | --- |
| `lsp.symbols [QUERY] [--file FILE…] [--limit N] [--workspace]` | `workspace/symbol`; with `--file` (or a preceding `.read`), `textDocument/documentSymbol` filtered by QUERY. |
| `lsp.definition FILE:LINE:COL` / `--symbol NAME` | `textDocument/definition`. |
| `lsp.references FILE:LINE:COL` / `--symbol NAME` | `textDocument/references`; `--include-declaration`. |
| `lsp.hover FILE:LINE:COL` / `--symbol NAME` | `textDocument/hover`, rendered from `MarkupContent`/`MarkedString`. |
| `lsp.rename FILE:LINE:COL NEW_NAME` / `--symbol NAME NEW_NAME` | `textDocument/rename`, then applies the `WorkspaceEdit`. |
| `lsp.diagnostics FILE…` | Opens the files, waits for `publishDiagnostics`, falls back to pull `textDocument/diagnostic`. |
| `lsp.servers [--stop\|--stop-all]` | Lists the registry/overrides and stops brokers. |
| `lsp.request METHOD [--params JSON] [--file FILE…]` | Raw request for methods without a dedicated prompt. |

Common flags: `--server CMD` (override the registry command), `--lang ID`
(pick by key or extension), `--config PATH`, `--timeout SEC`, `--no-broker`,
`--verbose`, `--json`.

### Chain composition

Like `.clang-tidy`, the `lsp.*` prompts fall back to the files the chain already
mentioned. When no FILE argument is given, they use `file_scope(prior_of(v)).files()`
and apply `.files.exclude` / `.files.scope`, so these work:

```bash
prompt .read core/lsp/broker.cpp .lsp.diagnostics
prompt .read core/lsp/broker.cpp .lsp.symbols
prompt .read core/lsp/broker.cpp .lsp.hover --line 0 --col 0
prompt .read core/lsp/broker.cpp .lsp.rename --line 0 --col 0 new_name --dry-run
prompt .read core/lsp/broker.cpp .lsp.request textDocument/hover --params '…'
```

Explicit FILE arguments always win over the chain. `lsp.symbols --workspace`
forces a workspace-wide search even when the chain has files. `lsp.definition`,
`lsp.references`, `lsp.hover` and `lsp.rename` use the first chain file when
their FILE positional is omitted; pass `--line`/`--col` for the position.

Positions are `FILE:LINE:COL` with **1-based** line and column, converted to the
protocol's 0-based form. `--line N` / `--col N` are **raw 0-based LSP values**
and are only needed when the file has no `:LINE:COL` suffix. Character units
follow the negotiated encoding: the client advertises
`general.positionEncodings = ["utf-8","utf-16"]` and picks the server's first
supported one (utf-16 by default).

`lsp.rename` applies by default. `--dry-run` prints a unified diff and writes
nothing; `--json` prints the raw `WorkspaceEdit` (and still applies unless
`--dry-run`). Edits that touch a path outside the git root (or the resolved
server root) are refused unless `--force` is passed.

## Configuration

`load_config` starts from the built-in registry (`config.cpp`, ~80 languages:
clangd, `typescript-language-server --stdio`, `pyright-langserver --stdio`,
`rust-analyzer`, `gopls`, `jdtls -data {workspace}`, …) and then merges JSON.
Search order:

1. `--config PATH` (exclusive: no other file is read)
2. `$PROMPT_LSP_CONFIG`
3. `$XDG_CONFIG_HOME/dana/lsp.json` (or `~/.config/dana/lsp.json`)
4. the nearest `.lsp.json` / `lsp.json`, walking up from the git root (or the
   working directory when there is no git root)

The project file is found from a subdirectory too: `load_config` walks up until
it finds one. Later files override earlier ones, and a server entry inherits the
registry entry with the same key, so you only write the fields you change:

```json
{
  "broker": { "idle_seconds": 900 },
  "servers": {
    "cpp": {
      "command": ["clangd", "--background-index", "--clang-tidy"],
      "extensions": ["cc", "cpp", "hpp"],
      "root_markers": ["compile_commands.json", "CMakeLists.txt"],
      "language_id": "cpp",
      "initialization_options": {},
      "settings": {},
      "env": ["CLANGD_FLAGS=--log=error"]
    },
    "ide-clangd": {
      "transport": "unix",
      "path": "/run/user/1000/clangd.sock",
      "initialized": true,
      "shared": false,
      "extensions": ["cpp"]
    }
  }
}
```

Transport fields: `transport` is `stdio` (default), `unix`/`unix_socket`
(`path` or `socket_path`) or `tcp` (`host`, `port`). `initialized: true` means
the endpoint already completed `initialize`; dana skips it and never sends
`shutdown`/`exit` to that server. `shared: false` forces a one-shot connection
even when the broker is available.

A standard LSP server owned by an editor usually talks over its private stdio,
so dana cannot attach to it. Use a socket/TCP endpoint when the IDE exposes one;
otherwise dana starts its own server, which still shares clangd's on-disk
background index.

## Broker

`run(v, …)` uses a per-`(root, server)` broker unless `--no-broker` or
`server.shared == false`. The broker is the same `prompt` binary in the hidden
`--lsp-broker` mode (`app/prompt/main.cpp` dispatches it before the chain
machinery), double-forked so it is reparented to init.

- Socket: `$XDG_RUNTIME_DIR/dana/lsp/<hash>.sock`, falling back to
  `$TMPDIR/dana-lsp-<uid>/<hash>.sock`. The directory is `0700`, the socket
  `0600`. The hash covers the canonical root, the server command, the
  transport/endpoint, initialization options, settings and env.
- Protocol: newline-delimited JSON, one request per connection, handled
  sequentially. Methods: `status`, `encoding`, `symbols`, `documentSymbols`,
  `definition`, `references`, `rename`, `hover`, `diagnostics`, `open`, `sync`,
  `request`, `shutdown`. `operations.cpp`'s `execute_operation` is the shared
  dispatch used by both the broker and the one-shot path.
- Lifetime: the broker owns one `client` and exits after `idle_seconds`
  (default 900; `broker.idle_seconds`, top-level `idle_seconds`, or the
  `--idle` broker flag). `lsp.servers --stop` / `--stop-all` sends `shutdown`.
- The broker keeps opened documents and their versions, so repeated queries
  reuse the same server and only send `didChange` when the file changed.

`lsp.request` and `lsp.diagnostics` use `run_sequence`, which opens every
requested file and sends the following steps on the **same** client in one-shot
mode. In broker mode each step opens its own connection (the broker protocol is
one request per connection) but the broker keeps the same language server and
open documents, so the sequence still shares state.

## Source map

| File | Responsibility |
| --- | --- |
| `core/lsp/protocol.*` | `Content-Length` framing, `make_request`/`make_response`/`make_notification`, `message_decoder`. |
| `core/lsp/uri.*` | `path_to_uri` / `uri_to_path`, percent encoding. |
| `core/lsp/transport.*` | Non-blocking stdio pipes (fork/exec, stderr drain) and Unix/TCP sockets. |
| `core/lsp/client.*` | JSON-RPC request/response loop, server-request handling, document cache, diagnostics. |
| `core/lsp/operations.*` | High-level operations, `execute_operation`, symbol/location collection. |
| `core/lsp/edit.*` | Position/offset conversion per encoding, `TextEdit`/`WorkspaceEdit` application, atomic write, unified diff. |
| `core/lsp/config.*` | Built-in registry, `.lsp.json` merge, root discovery, fingerprints. |
| `core/lsp/session.*` | Maps a `server_config` to `client_options` and opens/initializes a client. |
| `core/lsp/broker.*` | Daemon loop, socket setup, RPC dispatch. |
| `core/lsp/broker_client.*` | Socket path, acquire/spawn, `call`, `broker_running`, `stop_broker`. |
| `prompts/lsp_common.hpp` | Shared flag parsing, server/root resolution, `run`/`run_sequence`, formatting. |

## Tests

- `tests/unit/test_lsp_protocol.cpp` — framing, partial chunks, malformed input.
- `tests/unit/test_lsp_uri.cpp` — percent encoding, spaces/UTF-8, `localhost`.
- `tests/unit/test_lsp_edit.cpp` — UTF-16/UTF-32 offsets, overlapping edits, same-file merge, dry run.
- `tests/unit/test_lsp_config.cpp` — registry size, extension/language lookup, fingerprint, JSON round trip.
- `tests/unit/test_lsp_broker_path.cpp` — socket path determinism.
- `tests/integration/test_lsp.sh` + `tests/fixtures/fake_lsp_server.py` — every prompt, one-shot and broker reuse, rename apply/dry-run, raw request.

Run `ctest --test-dir build-debug -R lsp`.
