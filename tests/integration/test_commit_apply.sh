#!/usr/bin/env bash
# End-to-end `.commit +apply` / `+apply-all`. A stub `ai.gap-api` writes the
# commit message through --context-file, so the test proves the staging policy:
#   * +apply stages tracked edits/deletions but never untracked files;
#   * +apply-all also stages untracked files;
#   * an existing index is committed unchanged;
#   * --only limits what is staged;
#   * +apply without an AI sink is an error.
set -euo pipefail

prompt=$1

# The dispatcher reads stdin whenever it is not a terminal. These tests
# never feed the script's own stdin, so detach it: a caller with an open
# pipe (a harness, `... | bash`) would otherwise block every invocation.
exec </dev/null

tmp=$(mktemp -d "${TMPDIR:-/tmp}/prompt-commit-apply.XXXXXX")
trap 'rm -rf "$tmp"' EXIT

fail() {
    echo "test_commit_apply: $*" >&2
    exit 1
}

# The binary is copied beside the stub: `bin_tool` checks the executable's own
# directory first, so the real provider (network) never runs.
cp "$prompt" "$tmp/prompt"
prompt=$tmp/prompt
export PROMPT_AI_TOOL=1

cat >"$tmp/ai.gap-api" <<'STUB'
#!/bin/sh
f=""
for a in "$@"; do
    case "$a" in
        --context-file=*) f="${a#*=}" ;;
    esac
done
cat >/dev/null
if [ -z "$f" ]; then
    exit 0
elif [ "${FENCED:-0}" = 1 ]; then
    # Some models wrap the message in a Markdown fence; the commit must use the
    # block body, not the fence.
    printf '```text\nfeat: fenced message\n\nbody line\n```\n' >"$f"
else
    printf 'feat: stub commit message\n' >"$f"
fi
exit 0
STUB
chmod +x "$tmp/ai.gap-api"

setup() {
    rm -rf "$tmp/repo"
    mkdir -p "$tmp/repo"
    cd "$tmp/repo"
    git init -q
    git config user.email t@t
    git config user.name t
    printf 'one\n' >tracked.txt
    printf 'one\n' >other.txt
    git add tracked.txt other.txt
    git commit -qm init
}

run() {
    (cd "$tmp/repo" && "$prompt" "$@")
}

# --- tracked edits only --------------------------------------------------
setup
printf 'two\n' >tracked.txt
printf 'new\n' >untracked.txt
run .commit +apply .ai.gap >/dev/null
[[ $(git log -1 --pretty=%s) == 'feat: stub commit message' ]] || fail "wrong commit subject"
[[ $(git show --pretty= --name-only HEAD) == 'tracked.txt' ]] || fail "+apply committed more than tracked.txt"
[[ $(git status --porcelain) == '?? untracked.txt' ]] || fail "+apply touched untracked.txt"

# --- untracked included --------------------------------------------------
setup
printf 'two\n' >tracked.txt
printf 'new\n' >untracked.txt
run .commit +apply-all .ai.gap >/dev/null
[[ $(git show --pretty= --name-only HEAD | sort) == $'tracked.txt\nuntracked.txt' ]] ||
    fail "+apply-all did not commit the untracked file"
[[ -z $(git status --porcelain) ]] || fail "+apply-all left changes behind"

# --- explicit staging wins ----------------------------------------------
setup
printf 'two\n' >tracked.txt
printf 'three\n' >other.txt
git add other.txt
run .commit +apply .ai.gap >/dev/null
[[ $(git show --pretty= --name-only HEAD) == 'other.txt' ]] || fail "+apply ignored the staged index"
[[ $(git status --porcelain) == ' M tracked.txt' ]] || fail "+apply staged an unstaged file"

# --- --only limits staging ----------------------------------------------
setup
printf 'two\n' >tracked.txt
printf 'three\n' >other.txt
run .commit +apply --only tracked.txt .ai.gap >/dev/null
[[ $(git show --pretty= --name-only HEAD) == 'tracked.txt' ]] || fail "--only staged other.txt"
[[ $(git status --porcelain) == ' M other.txt' ]] || fail "--only left tracked.txt unstaged"

# --- fenced answer is unwrapped -----------------------------------------
setup
printf 'two\n' >tracked.txt
export FENCED=1
run .commit +apply .ai.gap >/dev/null
unset FENCED
[[ $(git log -1 --pretty=%s) == 'feat: fenced message' ]] || fail "fenced answer kept the fence"
[[ $(git log -1 --pretty=%b) == 'body line' ]] || fail "fenced answer lost the body"

# --- no AI sink ----------------------------------------------------------
setup
printf 'two\n' >tracked.txt
if run .commit +apply >/dev/null 2>"$tmp/err"; then
    fail "+apply without a sink succeeded"
fi
grep -q 'needs an AI sink' "$tmp/err" || fail "+apply without a sink printed no hint"

# --- filtered view cannot hide staged files ------------------------------
setup
printf 'two\n' >tracked.txt
printf 'three\n' >other.txt
git add other.txt
if run .commit +apply --only tracked.txt .ai.gap >/dev/null 2>"$tmp/err"; then
    fail "+apply with --only and a staged file succeeded"
fi
grep -q 'already-staged changes' "$tmp/err" || fail "+apply with --only printed no hint"
[[ $(git log -1 --pretty=%s) == 'init' ]] || fail "+apply committed despite the filter conflict"

echo "test_commit_apply: ok"
