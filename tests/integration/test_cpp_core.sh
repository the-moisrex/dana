#!/usr/bin/env bash
set -euo pipefail

prompt=$1

# The dispatcher reads stdin whenever it is not a terminal. These tests
# never feed the script's own stdin, so detach it: a caller with an open
# pipe (a harness, `... | bash`) would otherwise block every invocation.
exec </dev/null

prompt=$(cd "$(dirname "$prompt")" && pwd)/$(basename "$prompt")
tmp=$(mktemp -d "${TMPDIR:-/tmp}/prompt-cpp-core.XXXXXX")
trap 'rm -rf "$tmp"' EXIT

fail() {
    echo "test_cpp_core: $*" >&2
    exit 1
}

export PROMPT_CPP_CACHE_DIR="$tmp/cache"
export PROMPT_CPP_GUIDELINES="$tmp/Guidelines.md"
export HOME="$tmp/home"
mkdir -p "$HOME"

cat >"$PROMPT_CPP_GUIDELINES" <<'EOF'
# C++ Core Guidelines

## <a name="philosophy"></a>P: Philosophy

### <a name="ri-pre"></a>I.5: State preconditions (if any)

Reason: Preconditions should be stated.

## <a name="resource"></a>R: Resource management

### <a name="r-alloc"></a>R.11: Avoid calling `new` and `delete` explicitly

Reason: Avoid leaks.

### <a name="r-scoped"></a>R.5: Prefer scoped objects, don't heap-allocate unnecessarily

Reason: Scoped objects are simpler.

### <a name="r-owner"></a>R.20: Use `unique_ptr` or `shared_ptr` to represent ownership

Reason: Ownership.

## <a name="expr"></a>ES: Expressions and statements

### <a name="res-loop"></a>ES.71: Prefer a range-`for`-statement to a `for`-statement when there is a choice

Reason: Range-for is clearer.

## <a name="sl-str"></a>SL.str: String

### <a name="sl-str-1"></a>SL.str.1: Use `std::string` to own character sequences

Reason: Ownership.
EOF

out=$("$prompt" .cpp.core --list </dev/null)
[[ $out == *"I.5: State preconditions"* ]] || fail "--list did not include I.5"

out=$("$prompt" .cpp.core state-preconditions </dev/null)
[[ $out == *"State preconditions"* ]] || fail "slug lookup failed"

out=$("$prompt" .cpp.core "State preconditions" </dev/null)
[[ $out == *"State preconditions"* ]] || fail "title lookup failed"

out=$("$prompt" .cpp.core I.5 </dev/null)
[[ $out == *"State preconditions"* ]] || fail "key lookup failed"

out=$("$prompt" .cpp.core --search ownership </dev/null)
[[ $out == *"R.20"* ]] || fail "--search failed"

out=$("$prompt" .cpp.core --info i-5 </dev/null)
[[ $out == *"ri-pre"* ]] || fail "--info did not show the anchor"

cat >"$tmp/snippet.cpp" <<'EOF'
void f() {
    auto p = new int(3);
    delete p;
}
EOF

out=$("$prompt" .cpp.core --suggest "$tmp/snippet.cpp" --brief </dev/null)
[[ $out == *"R.11"* ]] || fail "--suggest did not report R.11"
[[ $out == *"R.5"* ]] || fail "--suggest did not report R.5"

cat >"$tmp/array.cpp" <<'EOF'
void f() {
    auto p = new int[3];
    delete[] p;
}
EOF

out=$("$prompt" .cpp.core --suggest "$tmp/array.cpp" --brief </dev/null)
[[ $out == *"R.5"* ]] || fail "--suggest did not correlate delete[] with new[]"

cat >"$tmp/loop.cpp" <<'EOF'
void f(int* a, int n) {
    for (int i = 0; i < n; ++i) {
        a[i] = 0;
    }
}
EOF

out=$("$prompt" .cpp.core --suggest "$tmp/loop.cpp" --brief </dev/null)
[[ $out == *"ES.71"* ]] || fail "--suggest did not report the index loop"

# No match is silent by default; --required turns it into an error.
out=$("$prompt" .cpp.core no-such-rule </dev/null)
[[ -z $out ]] || fail "no-match lookup should be silent"

if "$prompt" .cpp.core no-such-rule --required </dev/null >/dev/null 2>&1; then
    fail "--required should fail on a no-match lookup"
fi

out=$("$prompt" .cpp.core --search no-such-word </dev/null)
[[ -z $out ]] || fail "no-match search should be silent"

if "$prompt" .cpp.core --search no-such-word --required </dev/null >/dev/null 2>&1; then
    fail "--required should fail on a no-match search"
fi

# No chain context: silent no-op by default, error with --required.
out=$("$prompt" .cpp.core </dev/null)
[[ -z $out ]] || fail "no-context analysis should add nothing"

if "$prompt" .cpp.core --required </dev/null >/dev/null 2>&1; then
    fail "--required should fail without a snippet"
fi

# Prose context (a symbol header, a note) is not C++ and adds nothing.
out=$(printf 'Additional C++ symbol context:\n\nSymbol: slugify\n(no expansion found)\n' | "$prompt" .cpp.core --brief)
[[ -z $out ]] || fail "prose context should add nothing"

out=$(printf 'بسم الله الرحمن الرحیم\nاین یک یادداشت است.\n' | "$prompt" .cpp.core --brief)
[[ -z $out ]] || fail "a Persian note should add nothing"

if printf 'بسم الله الرحمن الرحیم\n' | "$prompt" .cpp.core --required >/dev/null 2>&1; then
    fail "--required should fail on a non-C++ note"
fi

out=$("$prompt" .cpp.core --complete state </dev/null)
[[ $out == *"state-preconditions"* ]] || fail "completion did not offer the slug"

out=$("$prompt" .cpp.core --complete I. </dev/null)
[[ $out == *"I.5"* ]] || fail "completion did not offer the rule key"

# `.cpp.core` is a sink: it reads the accumulated chain context from `.note`
# and appends the guidelines instead of replacing the note.
out=$("$prompt" .note 'Code:
```cpp
auto p = new int(3);
delete p;
```' .cpp.core --brief </dev/null)
[[ $out == *"Related C++ Core Guidelines"* ]] || fail "sink did not analyze the chain context"
[[ $out == *"R.11"* ]] || fail "sink did not report R.11"

# The append is visible to a later sink: `.save` writes the note and the added
# guidelines together.
saved="$tmp/saved.md"
"$prompt" .note 'KEEP-ME
```cpp
auto p = new int(3);
delete p;
```' .cpp.core --brief .save "$saved" </dev/null >/dev/null
grep -q 'KEEP-ME' "$saved" || fail "saved context lost the original note"
grep -q 'Related C++ Core Guidelines' "$saved" || fail "saved context lost the appended guidelines"

# The full chain: .symbol expands a symbol and .cpp.core analyzes the expansion.
if command -v clang >/dev/null 2>&1; then
    root=$(git rev-parse --show-toplevel 2>/dev/null || true)
    if [[ -n $root ]]; then
        out=$(cd "$root" && "$prompt" .symbol slugify .cpp.core --brief 2>/dev/null || true)
        [[ $out == *"Symbol: slugify"* ]] || fail ".symbol ... .cpp.core dropped the expanded symbol"
        [[ $out == *"SL.str.1"* ]] || fail ".symbol ... .cpp.core did not analyze the expanded symbol"
    fi
fi

# The index cache is written under PROMPT_CPP_CACHE_DIR.
compgen -G "$PROMPT_CPP_CACHE_DIR/*.cgidx" >/dev/null || fail "index cache was not written"

# Two processes may build the same cache concurrently; the temporary file names
# must not collide.
rm -rf "$PROMPT_CPP_CACHE_DIR"
"$prompt" .cpp.core --list </dev/null >"$tmp/parallel-a.out" &
pid_a=$!
"$prompt" .cpp.core --list </dev/null >"$tmp/parallel-b.out" &
pid_b=$!
wait "$pid_a" || fail "parallel cache build A failed"
wait "$pid_b" || fail "parallel cache build B failed"
cmp -s "$tmp/parallel-a.out" "$tmp/parallel-b.out" || fail "parallel cache builds disagree"
compgen -G "$PROMPT_CPP_CACHE_DIR/*.cgidx" >/dev/null || fail "parallel cache was not written"

echo "test_cpp_core: ok"
