---
name: Prompt Development
description: Work on the dana native C++ prompt dispatcher. Covers chain parsing, the build/test/lint workflow, how to add or change a prompt or sink registration, and how to port an external bin/ script into native C++.
---

# Prompt Development — `dana`

This directory builds the `prompt` command: a native C++ dispatcher where every
prompt is a `prompts/<name>.cpp` that registers itself. There is no scripting
runtime and no prompt-file scanning; the repo-wide guide is `../AGENTS.md`, and
this skill is the working guide for this subtree.

Companion skills: `chain-contract` (view/result/facts), `sinks`,
`prompt-files-and-functions`, `agentic-chains`, `compression`, `history`,
`runtime-helpers`, `completion`, `tool-calling`, `agent-loop`, `file-filter`,
`dogfooding` (use `prompt` itself to gather context and review changes).

## Repository layout

- `prompts/<name>.cpp` — one self-registering prompt per file.
- `runtime/` — the dispatcher and shared helpers (the old "SDK"): chaining,
  stage/view/result, facts, sinks, history, schema, extract, alias, and so on.
- `core/` — process, filesystem, git, glob, clipboard, strings, environment.
- `extract/` — one self-registering Markdown extractor per file.
- `compress/` — one self-registering compressor per file.
- `ai/` — the native AI engine (transport, providers, state, CLI).
- `app/prompt/main.cpp`, `app/md-extract/main.cpp`, `app/ai/main.cpp` — the
  three executables (`prompt`, `md.extract`, `ai.cli`).
- `tests/unit/` and `tests/integration/` — unit tests and shell scripts.

## Chain parsing

`parse_chain` (`runtime/chaining.cpp`) turns argv into invocations. A `.name`
or `-name` shorthand (or a bare head token) is looked up as a prompt name. In
the head position (nothing has matched yet) an unresolved shorthand is a hard
error (exit 2), so a typo like `prompt .dfsgfdsgfdgfds` is never silently
swallowed by the `auto` fallback. A path-like token containing `/`
(`prompt ./build.log`) is kept as an ordinary argument, and after the first
prompt has matched every `.foo` token is that prompt's argument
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
cmake --install build --prefix "$HOME/cmd" --component prompt                # bin/prompt, bin/md.extract, bin/ai.cli + ai.* symlinks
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

## Adding or changing a prompt

- **One file = one prompt.** A prompt is `prompts/<name>.cpp` implementing
  `static void execute_<name>(dana::view const& v, dana::result& r)` and
  `static void render_help_<name>(std::ostream&)`, ending with one registration:

  ```cpp
  DANA_PROMPT({
      .name           = "<name>",
      .summary        = "<summary>",
      .execute_fn     = &execute_<name>,
      .render_help_fn = &render_help_<name>,
  });
  ```

  `DANA_PROMPT` expands to an anonymous-namespace `bool const` whose initializer
  calls `dana::register_prompt(prompt_descriptor)`, so there is no variable to
  name and no `[[maybe_unused]]` to remember. CMake globs `prompts/*.cpp`, so no
  other file changes; registration runs at static-init time when `dana_lib` (a
  shared library) is loaded, and every executable references its symbols so the
  linker keeps the `DT_NEEDED` entry.
  The registry is a fixed array of `prompt_registry_capacity` (250) slots; a
  build that registers more aborts at startup (`register_prompt` prints and
  calls `std::abort`) rather than silently dropping a prompt, and
  `test_chaining` asserts the catalog fits.
  A data prompt and its data-free lens may share one file when they belong
  together (`tse_intraday.cpp` registers `tse.intraday` and
  `tse.intraday.analysis`); call `DANA_PROMPT` once per prompt.
- `<summary>` is the first help paragraph verbatim; it is what `prompt list`
  prints. The help's first line must be `Usage: prompt <name>`.
- `.tool_summary` is optional. Set it when the model-facing description should
  differ from the catalog summary (`.write` says "Write text to a file…" to a
  model, but its `prompt list` summary talks about the accumulated chain
  context). It defaults to `.summary`.
- The name is passed explicitly because dotted/dashed names (`git.diff`,
  `tse.find`, `clang-tidy`) cannot be derived from the identifier.
- A **sink** sets `.role = chain_role::sink` (see the `sinks` skill). It needs
  only its executor, help renderer and stream flag; the dispatcher owns the
  shared flags and the barrier ordering.
- A prompt that **embeds file content** sets `.files = file_effect::embeds`, and
  one that **changes the chain-wide file filter** (`.files.only`,
  `.files.exclude`, `.files.scope`) sets `.files = file_effect::filters`; both
  serialize a batch so a later segment sees their facts. The enum makes the old
  illegal `emits_files`+`filters_files` pair unrepresentable.
- Every field beyond `.name`/`.summary`/`.execute_fn`/`.render_help_fn` has a
  default, so only the non-defaults are written: `.complete_fn`, `.preflight`,
  `.declare`, `.finalize`, `.stream_output = false`, `.keeps_stdin = true`,
  `.takes_body = true`, `.record = false`, `.files`, and `.input`.
  Designated initializers must follow the declaration order in
  `runtime/prompt_registry.hpp`; the struct is ordered so the common fields come
  first.
- `.record` (default `true`) opts a prompt out of the history store; the
  `.history*` family sets it to `false`, since browsing the store must not append
  to it.
- `.preflight` runs before the batch forks (cheap validation only); `.declare`
  publishes argv-derived facts before the batch (see `chain-contract`).
- `.finalize` is the **post-chain** hook, set on the same descriptor
  (`.finalize = &finalize_commit`). `runtime/finalize` runs it once per
  descriptor in argv order, after every segment has finished, on both the sink
  and no-sink paths, with the final `finalize_view`
  (`args`/`env`/`known`/`text`/`incomplete`). It throws `prompt_error` on failure
  and the runner prints it and returns the exit code, like a preflight. Use it
  when a prompt must act on what a *later* sink produced — only `.commit`'s
  `+apply` needs it today, to stage and commit the AI message.
- `.input` is the prompt's typed tool declaration (`schema::input`, built with
  `schema::make_input({...}, {...})`). A prompt that sets it is a *callable
  tool*: `.tools --for chat` advertises it and `.tools.run` can execute a model's
  JSON call against it. The descriptor's name and `tool_summary` are the tool's
  identity; the schema carries only parameters and operands.

- `--` ends option parsing for **every** prompt: `invocation_wants_help` stops
  scanning there, so `.exec -- shutdown -h now` passes `-h` to the command
  instead of rendering help. Do not add a per-prompt exception for this.

## Porting an external `bin/` tool into a prompt

A prompt that shells out to `dana::fs::bin_tool("name", ...)` can usually be
made native. Do this when the tool is a self-contained script (bash/Python) and
the prompt is its only caller.

1. **Read the contract, not just the happy path.** Open the script and the
   prompt together (`prompt .read SCRIPT prompts/<name>.cpp` — see the
   `dogfooding` skill). Note: argument parsing and the `Suite Test`-style
   combinations, file discovery, dedup/order, the exact stdout bytes, every
   stderr message, exit codes, and whether stdin is consumed or embedded.
2. **Keep the prompt's CLI, then decide how faithful to be.** The prompt's help
   is the contract. Implement the subset it documents; if the old prompt passed
   extra forms through to the script (explicit files, two-token names), preserve
   them or update the help deliberately.
3. **Reuse the core helpers instead of re-opening loops.** `git::tracked_files`
   for the index, `git::grep` for a boolean search, `text::regex_escape`,
   `text::strip`, `text::split_lines`, `embed::trim_context_nl`, and
   `process::run_command` only when a real external tool is unavoidable. Put
   one-off helpers in an anonymous namespace in the prompt file; add a
   `core/` module only when a second caller appears.
4. **Match the bytes.** The prompt output is consumed by chains and compared in
   reviews. Mirror separators, trailing newlines, the `// File:`/`// Test:`
   headers, the `--head` trimming, and the no-match/usage messages exactly.
5. **Verify against the original.** Create a throwaway git repo with fixtures
   (macros, comments, strings, raw strings, nested braces, duplicate suites) and
   diff the old script's output against the new prompt's fenced output and
   stderr for several queries (`--exact`, prefix, slash/macro forms, missing
   names, explicit files). Then build Release + Debug, run
   `clang-format -i`, and `clang-tidy -p build` on the file. Newer LLVM
   clang-tidy reports baseline warnings that existing prompts also emit; fix the
   ones in your new code and do not chase the pre-existing noise.
6. **Finish with a dogfooding review** (`prompt .verify .chat.dseek
   --no-thinking`) before declaring the port done.
