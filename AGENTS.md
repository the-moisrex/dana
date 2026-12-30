# AGENTS.md — `dana` (native tool dispatcher, C++)

This directory builds the `prompt` command: a native C++ dispatcher where every
prompt is a `tools/<name>.cpp` that registers itself. There is no scripting
runtime and no prompt-file scanning; the repo-wide guide is `../AGENTS.md`.

The working guide is split into focused skills under `.agents/skills/`. Each
`.agents/skills/<id>/SKILL.md` is self-contained; load the one that matches the
task instead of reading the whole guide. `.agents/skills` is a default discovery
location for OpenCode and other agent tools, so no config file is needed.

## Skill index

| Skill | Use it for |
| --- | --- |
| `tool-development` | Chain parsing, build/test/lint, adding or changing a tool or sink registration, and porting an external `bin/` script to native C++. **Start here.** |
| `dogfooding` | Use `prompt` itself **before** exploring: gather context with `.read.grep`/`.files`/`.git.diff`, offload judgment to `.ai.*`, and batch a whole chain into one invocation. |
| `chain-contract` | `dana::basic_context`, errors, stdin, parallelism, facts and merge rules, output bytes, text rendering. |
| `file-filter` | `.files.only` / `.files.exclude` / `.files.scope` and the shared `file_filter`/`file_scope` helpers. |
| `prompt-files-and-functions` | `*.prompt` splicing/tokenizer/resolution and the `.func` chain-template pre-pass. |
| `sinks` | Sink barriers, shared flags, streaming, passthrough/clear/save hints, stash, path transforms, and the `ai.*` providers with network resilience. |
| `agentic-chains` | `.expect`, `.extract`, `.exec`, `.each`, body parsing, permissions, and the Markdown extractor engine. |
| `compression` | `compress/`, `.compress`, `.compress.list`, `.project`, `.compress.delegate`. |
| `session` | The unified SQLite state store (`dana.db`): sessions/turns/segments, facts timeline, forking/branching, workspaces/tabs, blobs, migrations. **Start here for any state work.** |
| `history` | The history query layer over the session store: `.history` family, `.last`, `.history.find`, `.history.purge`, env knobs. |
| `runtime-helpers` | Reference for every `runtime/` helper so tools reuse them instead of re-open-coding loops. |
| `completion` | `--complete` / `--complete-line`, flag auto-completion, positional callbacks, function/prompt-file candidates. |
| `tool-calling` | The tool-calling harness: typed schemas, `schema::parse`, `.tools`, `.tools.run`, extractors, canonical call/result, the shared executor, native vs text transports, sessions/transcript, the policy engine, compaction, MCP and ACP. |
| `agents` | The `agents/` layer: ordinary agent node functions, `agent_context`, flags/UI/tool-batch/permission/prompt-builder helpers, auto-registered `.ai.*`/`.chat.*` names, path aliasing, and the `plain`/`plan`/`build` nodes. **Start here for any AI-agent work.** |
| `lsp` | The native LSP client behind `lsp.*` (symbols, definition, references, hover, rename, diagnostics, servers, request), the reusable broker and `.lsp.json` overrides. |
| `ui-components` | The `ui/` component layer: aggregate components, typed callback actions, codecs, reflection seam, `co_yield` dispatch, ACP `component`/`session/action` wire protocol, and TUI rendering. |
| `tui` | `dana-tui` under `tui/`: the ACP client/agent split, chain mode (`.note`/`.reply`), the cell screen and element layout, the app model/view, input handling, autocomplete, and the test workflow. |

## Quick start

```bash
cmake --preset default && cmake --build --preset default -j 8                 # Release (Ninja + ccache)
cmake --preset dev && cmake --build --preset dev -j 8                         # Debug (no tests)
cmake --preset dev-tests && cmake --build --preset dev-tests -j 8
ctest --preset dev                                                            # Debug + tests
cmake --preset dev-clean && cmake --build --preset dev-clean -j 8            # Debug + full project PCH (clean/CI)
cmake --preset dev-asan && cmake --build --preset dev-asan -j 8
ctest --preset dev-asan                                                       # ASan + tests
clang-format -i $(git ls-files '*.cpp' '*.hpp')
clang-format --dry-run -Werror $(git ls-files '*.cpp' '*.hpp')
clang-tidy -p build $(git ls-files '*.cpp' ':!tests')                        # zero findings
clang-tidy -p build-debug $(git ls-files 'tests/**/*.cpp')                   # zero findings
cmake --install build --prefix "$HOME/.local" --component prompt              # bin/prompt, bin/md.extract, bin/ai.cli + ai.* symlinks
```

The build type is **not** defaulted (only the `Debug` branch adds the warning
flags), so pass `-DCMAKE_BUILD_TYPE=Release` for the installed binary. `Debug`
adds `-g -Wall -Wpedantic -Wextra -Wconversion -Wshadow` and must stay
warning-free under **both GCC and clang**. AddressSanitizer is opt-in via
`-DDANA_ENABLE_ASAN=ON` (the `dev-asan` preset), and tests are opt-in via
`-DDANA_BUILD_TESTS=ON` (the `dev-tests` and `dev-asan` presets). `dana_lib`
uses a precompiled header for the standard library and nlohmann; set
`-DDANA_FULL_PCH=ON` (the `dev-clean` preset) to also precompile the stable
project tool headers for faster clean builds, and `-DDANA_UNITY_BUILD=ON` to
batch its translation units. Tools declare descriptors via
`runtime/tool_descriptor.hpp`; `runtime/tool_registry.hpp` is for registry
queries and internals, so keep it out of frequently-included headers. `.clang-tidy` is
warnings-as-errors; the whole tree must stay clang-format clean.

See `tool-development` for the full workflow and the tool-registration
contract.

During implementation, make C++ Core Guidelines and clang-tidy happy, reduce allocations to minimum, and prefer enums/integers/bit-maniuplation/... over string views, and string views over strings; Be mindful of performance, but make sure the design is simple, and extensible.