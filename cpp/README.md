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

The parsed index is cached next to the source as `<fnv1a-of-absolute-path>.cgidx`.
The cache records the source's size and mtime; `+verify` also re-hashes the
document, `+rebuild` ignores the cache, and `+refresh` re-downloads the source
first.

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
the chain context. It understands the `.spp`/`.files` shape: a `File: path:line`
header and `  12: code` line prefixes are stripped, and evidence points at the
original line number. When there are no fences the whole text is one block.

Tokenization uses libclang when the build found it (`PROMPT_HAVE_LIBCLANG`):
comments and literals are skipped, and inactive preprocessor ranges are ignored.
Without libclang, or when libclang cannot parse a fragment, a small scanner
provides the same token stream contract.

## Adding a pattern

Edit `patterns.hpp`. Each entry maps a consecutive token sequence to a rule key:

```cpp
{.rule = "R.11", .reason = "Explicit allocation with new.", .direct = true, .tokens = {"new"}},
```

- `tokens` is matched consecutively; an empty entry ends the sequence, so a
  one-token pattern is `{"new"}`.
- `direct = true` marks a rule the snippet clearly violates or exercises;
  `direct = false` is a related rule worth reviewing.
- A pattern whose rule key is absent from the indexed document is skipped, so a
  stale entry is harmless.

Contextual rules that need more than a token sequence live in `analysis.cpp`
(for example a name assigned from `new` and later passed to `delete` suggests
`R.5`).

## Public surface

| File | Responsibility |
|---|---|
| `source.hpp/.cpp` | Locate, download, and cache the Markdown. |
| `guidelines.hpp/.cpp` | Parse headings, generate slugs/aliases, resolve/search, render, and cache the index. |
| `snippet.hpp/.cpp` | Extract fenced blocks and tokenize with libclang or the fallback scanner. |
| `patterns.hpp` | The editable token-pattern catalog. |
| `analysis.hpp/.cpp` | Match patterns against snippets and collect evidence. |
