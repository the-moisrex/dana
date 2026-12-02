#!/usr/bin/env bash
# End-to-end `.verify` / `.commit` change filtering: positional FILE arguments and
# --only/--exclude must restrict the context to the selected changes (full files
# and diffs), `.files.only` must apply too, and completion must offer only changed
# files.
set -euo pipefail

prompt=$1
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

cd "$work"
git init -q
git config user.email t@t
git config user.name t
mkdir -p sub
printf 'x1\nx2\n' > sub/b.cpp
printf 'a1\na2\n' > a.cpp
printf 'readme\n' > README.md
git add -A
git commit -qm init

printf 'x1\nx2 changed\n' > sub/b.cpp
printf 'a1\na2 changed\n' > a.cpp

fail=0
check() {
    local what=$1 want=$2 got=$3
    if [ "$got" != "$want" ]; then
        echo "FAIL: $what (want $want, got $got)" >&2
        fail=1
    fi
}

# --- .verify -------------------------------------------------------------
out=$("$prompt" .verify --only sub 2>/dev/null)
check "verify --only: sub file block" 1 "$(printf '%s\n' "$out" | grep -c '^File: sub/b[.]cpp')"
check "verify --only: sub diff" 1 "$(printf '%s\n' "$out" | grep -c '^diff --git a/sub/b[.]cpp')"
check "verify --only: no a.cpp" 0 "$(printf '%s\n' "$out" | grep -c 'a[.]cpp')"

out=$("$prompt" .verify sub 2>/dev/null)
check "verify positional: sub diff" 1 "$(printf '%s\n' "$out" | grep -c '^diff --git a/sub/b[.]cpp')"
check "verify positional: no a.cpp" 0 "$(printf '%s\n' "$out" | grep -c 'a[.]cpp')"

out=$("$prompt" .files.only sub .verify 2>/dev/null)
check "verify .files.only: sub diff" 1 "$(printf '%s\n' "$out" | grep -c '^diff --git a/sub/b[.]cpp')"
check "verify .files.only: no a.cpp" 0 "$(printf '%s\n' "$out" | grep -c 'a[.]cpp')"

# No explicit output mode still shows diffs (--full-diff is the default).
out=$("$prompt" .verify --uncommitted 2>/dev/null)
check "verify --uncommitted: has diff" 1 "$(printf '%s\n' "$out" | grep -c '^```diff')"

# --- .commit -------------------------------------------------------------
out=$("$prompt" .commit --only sub 2>/dev/null)
check "commit --only: sub diff" 1 "$(printf '%s\n' "$out" | grep -c '^diff --git a/sub/b[.]cpp')"
check "commit --only: no a.cpp" 0 "$(printf '%s\n' "$out" | grep -c 'a[.]cpp')"

out=$("$prompt" .commit sub 2>/dev/null)
check "commit positional: sub diff" 1 "$(printf '%s\n' "$out" | grep -c '^diff --git a/sub/b[.]cpp')"
check "commit positional: no a.cpp" 0 "$(printf '%s\n' "$out" | grep -c 'a[.]cpp')"

out=$("$prompt" .commit --exclude sub 2>/dev/null)
check "commit --exclude: no sub" 0 "$(printf '%s\n' "$out" | grep -c 'sub/b[.]cpp')"
check "commit --exclude: keeps a.cpp" 1 "$(printf '%s\n' "$out" | grep -c '^diff --git a/a[.]cpp')"

# --- .files.only reaches the engines --------------------------------------
out=$("$prompt" .files.only sub .grep x 2>/dev/null)
check "files.only dir + grep" 2 "$(printf '%s\n' "$out" | grep -c 'sub/b[.]cpp:')"
check "files.only dir + grep: no a.cpp" 0 "$(printf '%s\n' "$out" | grep -c 'a[.]cpp:')"

out=$("$prompt" .files.only 'sub/*' .grep x 2>/dev/null)
check "files.only path glob + grep" 2 "$(printf '%s\n' "$out" | grep -c 'sub/b[.]cpp:')"

# --- completion ----------------------------------------------------------
# An unchanged file is not offered; the changed ones are.
printf 'unchanged\n' > unchanged.txt
git add unchanged.txt
git commit -qm add-unchanged

out=$("$prompt" .verify --complete un 2>/dev/null)
check "verify completion: no unchanged file" 0 "$(printf '%s\n' "$out" | grep -c 'unchanged[.]txt')"

out=$("$prompt" .verify --complete sub 2>/dev/null)
check "verify completion: sub file" 1 "$(printf '%s\n' "$out" | grep -c 'sub/b[.]cpp')"

out=$("$prompt" .commit --complete sub 2>/dev/null)
check "commit completion: sub file" 1 "$(printf '%s\n' "$out" | grep -c 'sub/b[.]cpp')"

out=$("$prompt" .commit --complete '' --only 2>/dev/null)
check "commit --only value completion: sub file" 1 "$(printf '%s\n' "$out" | grep -c '^sub/b[.]cpp$')"

# `.files.only` takes file patterns; its argument completes even when the step
# follows `.verify` on the same chain.
out=$("$prompt" --complete-line sub .verify .files.only 2>/dev/null)
check "verify .files.only completion: sub file" 1 "$(printf '%s\n' "$out" | grep -c '^sub/b[.]cpp')"

out=$("$prompt" --complete-line sub .files.only 2>/dev/null)
check "files.only completion: sub file" 1 "$(printf '%s\n' "$out" | grep -c '^sub/b[.]cpp')"

if [ "$fail" -ne 0 ]; then
    exit 1
fi
echo "test_change_filters: ok"
