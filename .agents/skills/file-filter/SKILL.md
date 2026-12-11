---
name: file-filter
description: The chain-wide file filter in dana (.files.only, .files.exclude, .files.scope) and the shared runtime file_filter/file_scope helpers that every file-selecting prompt applies.
---

# Chain-wide file filter (`.files.only`, `.files.exclude`, `.files.scope`)

Companion skills: `chain-contract`, `runtime-helpers`, `prompt-development`.

Three silent chain steps narrow what every file prompt in the same batch sees;
they emit nothing (their report goes to stderr), so they never alter the context
or the clipboard. `prompts/files_only.cpp`, `files_exclude.cpp` and
`files_scope.cpp` register with `.files = file_effect::filters` (serializing a
batch so a later `.files`/`.read` in it sees the fact). Filter steps are
**batch-global, not positional**: `main.cpp`'s `batch_execution_order` runs every
`file_effect::filters` segment before the rest of its sink-delimited run, so a filter
written after a file prompt still applies to it (the prompt emits nothing, so the
reorder leaves the output untouched). Two consequences: `.files.exclude` steps
accumulate (union), `.files.only` steps accumulate as AND groups, and
`.files.scope` steps collapse to the last one in the batch (no mid-batch scope
changes). A sink (`.ai.*`, `.clear`, `.save`) ends the batch, so a filter after
it only affects the following batch.

- **`.files.only [PATTERN…]`** publishes `keys::included_files`. Patterns in one
  invocation are OR-ed; repeated invocations are AND-ed (each step adds a group
  a file must also match). The fact stores groups separated by a blank line, with
  patterns inside a group separated by a newline. A pattern is matched like an
  exclusion pattern: absolute path, git-relative path, scope-relative path,
  basename, and a wildcard-free directory name (its subtree, or a path component
  when it has no `/`). With no PATTERN it opens `fzf -m` over the non-excluded
  candidates (ignoring the existing include groups, so you can add another
  group). `--clear` drops every group, `--list` prints them on stderr.
- **`.files.exclude [PATTERN…]`** publishes `keys::excluded_files`: the union of
  the prior patterns and its own, newline-separated. Matching is the same as
  `.files.only`. Exclusion always wins over inclusion. With no PATTERN it opens
  `fzf -m` over the candidates and excludes the picks. `--clear` drops every
  exclusion, `--list` prints them on stderr.
- **`.files.scope [DIRECTORY]`** publishes `keys::file_root` (absolute, last
  writer wins). It becomes the default search path of `.grep`, `.glob`,
  `.files.grep` and `.read.grep`, the candidate root of `.files`/`.git.files`'
  picker, the first place a relative FILE argument is resolved, and an implicit
  git pathspec for `.git-dirty`, `.git.diff`, `.git.worktree.*`, `.verify` and
  `.commit`. With no DIRECTORY it opens `fzf -m` over the directories (plus the
  scope itself). `--clear`/`--list` as above.

`runtime/file_filter.hpp` is the shared read-only filter: `file_filter::from(prior,
env)` builds it from the facts, `included(path)` checks every include group,
`excluded(path)` matches the exclusion patterns, `selected(path)` is
`included && !excluded`, `with(includes, excludes)` returns a copy with another
AND group and merged exclusions, `resolve(env, arg)` tries the scope before the
normal resolver, `candidates()`/`directories()` produce the picker's (git-listed
or walked) entries that are `selected()`, and
`rg_globs()`/`grep_excludes()`/`rg_includes()`/`grep_includes()` translate the
patterns into `rg -g` / GNU grep `--exclude`/`--exclude-dir`/`--include` flags.
The engine globs are only an optimization: prompts that can inspect each path
post-filter with `selected()` so the AND groups are exact (`.grep` uses
`--null`/`-Z` records for this). `filter_diff(diff)` keeps only the unified-diff
blocks whose path is selected and preserves the leading text.
`select_files(env, filter)` and `select_directories(env, filter)` pipe those
candidates to `fzf -m`; callers keep the bare `select_files(env)` when the
filter is empty so `$FZF_DEFAULT_COMMAND` still applies. `core/glob.hpp`'s
`dana::glob::match`/`has_wildcard` is the one matcher, shared with
`core/git.cpp`'s diff path filter. The reach is every prompt that selects or
embeds files (`.files`, `.read`, `.files.grep`/`.read.grep`, `.grep`, `.glob`,
`.git.files`, `.git-dirty`, `.git.diff`, `.git.worktree.files`/`.diff`,
`.verify`, `.commit`, `.paths`, `.clang-tidy`, `.compress`, `lsp.*`).
Instructions-only prompts (`.bigo`, `.plan`, `.docstring`) take no FILE
arguments and are not filtered.

`.verify` and `.commit` also treat a bare positional argument as `--only`, and
both set `files_completion = file_completion::changed`, so their positional
argument and `--only`/`--exclude` values complete to `git::changed_files()`
(staged, unstaged and untracked paths) instead of the whole repository. Known
limitation: `.each`/`.exec` child runs start from a fresh fact store, so they do
not inherit the filters or the scope.
