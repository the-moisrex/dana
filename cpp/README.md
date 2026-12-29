# `cpp/` — the C++ Core Guidelines indexer

This directory backs the `.cpp.core` prompt. It parses the upstream
`CppCoreGuidelines.md` into an in-memory index, resolves slugs/keys/anchors and
titles, searches section text, and analyzes a C++ snippet for related rules.

## Data source

The Markdown is located in this order:

1. `$PROMPT_CPP_GUIDELINES` (an explicit local file, never downloaded)
2. `<git-root>/cpp/Guidelines.md`
3. `<working-dir>/cpp/Guidelines.md`
4. `$PROMPT_CPP_CACHE_DIR/CppCoreGuidelines.md`
5. `$XDG_CACHE_HOME/prompt/cpp/CppCoreGuidelines.md`
6. `~/.cache/prompt/cpp/CppCoreGuidelines.md`

When none of those exist, the file is downloaded from the upstream repository
and written atomically to the cache. `$PROMPT_CPP_CACHE_DIR` therefore makes the
cache relocatable (the tests use it). Set `PROMPT_CPP_GUIDELINES_URL` to change
the download URL.

The parsed index is cached in the cache directory as
`<fnv1a-of-absolute-path>.cgidx` (not next to the source). The cache records the
source's size and mtime; `+verify` also re-hashes the document, `+rebuild`
ignores the cache, and `+refresh` re-downloads the source first.

## Slugs, keys, and aliases

A heading such as

```markdown
### <a name="ri-pre"></a>I.5: State preconditions (if any)
```

gets:

| Kind | Value |
|---|---|
| primary slug | `i-5` |
| rule key | `I.5` |
| anchor | `ri-pre` |
| title aliases | `state-preconditions-if-any`, `state-preconditions` |

Non-numbered headings use a parent-prefixed title slug
(`c-core-guidelines/r-resource-management`). Resolution tries an exact
slug/alias/key/anchor, then a prefix, then a substring of the title. `--search`
scans titles and direct bodies case-insensitively; every whitespace-separated
term must match.

## Snippet analysis

`extract_cpp_blocks` pulls fenced `cpp`/`c++`/`cxx`/`cc`/`c`/header blocks out of
the chain context. It understands the `.symbol`/`.files` shape: a `File: path:line`
header and `  12: code` line prefixes are stripped, and evidence points at the
original line number. When there are no fences, the whole text is one block only
if it looks like C++ (it contains `;`, braces, `#include`, `#define`, or a
comment); prose such as a symbol header or a note is ignored.

Tokenization uses libclang when the build found it (`PROMPT_HAVE_LIBCLANG`):
comments and string/character literals are skipped, numeric literals are kept
for the magic-constant check, and inactive preprocessor ranges are ignored.
Without libclang, or when libclang cannot parse a fragment, a small scanner
provides the same token stream contract and blanks inactive `#if 0` ranges.

Analysis runs in three passes:

1. **Token patterns** (`patterns.hpp`) for constructs with a recognizable spelling.
2. **Structural checks** (`analysis.cpp`) for scope-aware `new`/`delete`
   correlation, `new[]`/`delete[]` matching, magic constants, and naming.
3. **libclang AST checks** (`ast.cpp`) for loop shapes, declarations, class
   layout, casts, call targets, and other syntax a token stream cannot see.

A final **title-token fallback** gives every rule whose title names a code
construct (for example `` `#include` `` or `` `std::string_view` ``) at least one
detector, even when it has no dedicated pattern or AST check. `--exhaustive`
adds one related hit for every rule in a category the snippet exercises, so
`--coverage` reports a detection path for every indexed rule. `--required` turns
a no-result lookup or analysis into an error; by default `.cpp.core` adds nothing
to the chain context when there is nothing to say.

## Adding a pattern

Edit `patterns.hpp`. Each entry maps a consecutive token sequence to a rule key:

```cpp
{.rule = "R.23", .reason = "Prefer make_unique for unique ownership.", .direct = false, .tokens = {"make_unique"}},
```

- `tokens` is matched consecutively; an empty entry ends the sequence, so a
  one-token pattern is `{"make_unique"}`.
- `direct = true` marks a rule the snippet clearly violates or exercises;
  `direct = false` is a related rule worth reviewing.
- A one-token pattern built from a common keyword or operator (`new`, `const`,
  `template`, `[`) is treated as broad: it is skipped by default so the output
  stays precise, and only `--exhaustive` reports it. Use a multi-token or
  distinctive pattern instead.
- A pattern whose rule key is absent from the indexed document is skipped, so a
  stale entry is harmless.

Contextual rules that need more than a token sequence live in `analysis.cpp`
(for example a name assigned from `new` and later passed to `delete` suggests
`R.5`), or in `ast.cpp` when they need the libclang AST. The title-token
fallback in `analysis.cpp` covers the rest automatically.

## Public surface

| File | Responsibility |
|---|---|
| `source.hpp/.cpp` | Locate, download, and cache the Markdown. |
| `guidelines.hpp/.cpp` | Parse headings, generate slugs/aliases, resolve/search, render, and cache the index. |
| `snippet.hpp/.cpp` | Extract fenced blocks and tokenize with libclang or the fallback scanner. |
| `patterns.hpp` | The editable token-pattern catalog. |
| `ast.hpp/.cpp` | libclang AST detectors for constructs a token stream cannot see. |
| `analysis.hpp/.cpp` | Match patterns, structural checks, AST findings, and the title fallback. |
| `io.hpp` | Unique temporary paths for concurrent cache writers. |
