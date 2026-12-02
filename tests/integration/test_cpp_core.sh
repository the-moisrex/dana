#!/usr/bin/env bash
set -euo pipefail

prompt=$1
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

# The index cache is written under PROMPT_CPP_CACHE_DIR.
compgen -G "$PROMPT_CPP_CACHE_DIR/*.cgidx" >/dev/null || fail "index cache was not written"

echo "test_cpp_core: ok"
