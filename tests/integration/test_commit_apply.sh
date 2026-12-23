#!/usr/bin/env bash
# End-to-end `.commit +apply` / `+apply-all`. A local HTTP stub answers as the
# `.ai.gap.plain` API provider, so the test proves the staging policy:
#   * +apply stages tracked edits/deletions but never untracked files;
#   * +apply-all also stages untracked files;
#   * an existing index is committed unchanged;
#   * --only limits what is staged;
#   * +apply without an AI sink is an error.
set -euo pipefail

prompt=$(realpath "$1")

# The dispatcher reads stdin whenever it is not a terminal. These tests
# never feed the script's own stdin, so detach it: a caller with an open
# pipe (a harness, `... | bash`) would otherwise block every invocation.
exec </dev/null

tmp=$(mktemp -d "${TMPDIR:-/tmp}/prompt-commit-apply.XXXXXX")
trap 'kill "${server_pid:-}" 2>/dev/null || true; rm -rf "$tmp"' EXIT

fail() {
    echo "test_commit_apply: $*" >&2
    exit 1
}

export PROMPT_STATE_DIR="$tmp/state"
export PROMPT_HISTORY_DIR="$tmp/history"

cat >"$tmp/server.py" <<'PY'
import json
import os
import sys
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

port_file, fenced_file = sys.argv[1], sys.argv[2]


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *args):
        pass

    def _body(self):
        length = int(self.headers.get("Content-Length") or 0)
        return self.rfile.read(length) if length else b""

    def do_POST(self):
        self._body()
        if os.path.exists(fenced_file):
            content = "```text\nfeat: fenced message\n\nbody line\n```\n"
        else:
            content = "feat: stub commit message\n"
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.send_header("Cache-Control", "no-cache")
        self.send_header("Connection", "close")
        self.end_headers()
        for event in (
            {"choices": [{"delta": {"content": content}}]},
            {"choices": [{"delta": {}, "finish_reason": "stop"}]},
        ):
            self.wfile.write(("data: " + json.dumps(event) + "\n\n").encode())
            self.wfile.flush()
        self.wfile.write(b"data: [DONE]\n\n")
        self.wfile.flush()


server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
with open(port_file, "w", encoding="utf-8") as handle:
    handle.write(str(server.server_address[1]))
threading.Thread(target=server.serve_forever, daemon=True).start()
threading.Event().wait()
PY

python3 "$tmp/server.py" "$tmp/port" "$tmp/fenced" &
server_pid=$!
for _ in $(seq 1 100); do
    [[ -s "$tmp/port" ]] && break
    sleep 0.05
done
[[ -s "$tmp/port" ]] || fail "the stub server did not start"
base="http://127.0.0.1:$(cat "$tmp/port")"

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

sink=(.ai.gap.plain --base-url "$base" --api-key test -m stub-model --no-thinking)

# --- tracked edits only --------------------------------------------------
setup
printf 'two\n' >tracked.txt
printf 'new\n' >untracked.txt
run .commit +apply "${sink[@]}" >/dev/null
[[ $(git log -1 --pretty=%s) == 'feat: stub commit message' ]] || fail "wrong commit subject"
[[ $(git show --pretty= --name-only HEAD) == 'tracked.txt' ]] || fail "+apply committed more than tracked.txt"
[[ $(git status --porcelain) == '?? untracked.txt' ]] || fail "+apply touched untracked.txt"

# --- untracked included --------------------------------------------------
setup
printf 'two\n' >tracked.txt
printf 'new\n' >untracked.txt
run .commit +apply-all "${sink[@]}" >/dev/null
[[ $(git show --pretty= --name-only HEAD | sort) == $'tracked.txt\nuntracked.txt' ]] ||
    fail "+apply-all did not commit the untracked file"
[[ -z $(git status --porcelain) ]] || fail "+apply-all left changes behind"

# --- explicit staging wins ----------------------------------------------
setup
printf 'two\n' >tracked.txt
printf 'three\n' >other.txt
git add other.txt
run .commit +apply "${sink[@]}" >/dev/null
[[ $(git show --pretty= --name-only HEAD) == 'other.txt' ]] || fail "+apply ignored the staged index"
[[ $(git status --porcelain) == ' M tracked.txt' ]] || fail "+apply staged an unstaged file"

# --- --only limits staging ----------------------------------------------
setup
printf 'two\n' >tracked.txt
printf 'three\n' >other.txt
run .commit +apply --only tracked.txt "${sink[@]}" >/dev/null
[[ $(git show --pretty= --name-only HEAD) == 'tracked.txt' ]] || fail "--only staged other.txt"
[[ $(git status --porcelain) == ' M other.txt' ]] || fail "--only left tracked.txt unstaged"

# --- fenced answer is unwrapped -----------------------------------------
setup
printf 'two\n' >tracked.txt
touch "$tmp/fenced"
run .commit +apply "${sink[@]}" >/dev/null
rm -f "$tmp/fenced"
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
if run .commit +apply --only tracked.txt "${sink[@]}" >/dev/null 2>"$tmp/err"; then
    fail "+apply with --only and a staged file succeeded"
fi
grep -q 'already-staged changes' "$tmp/err" || fail "+apply with --only printed no hint"
[[ $(git log -1 --pretty=%s) == 'init' ]] || fail "+apply committed despite the filter conflict"

echo "test_commit_apply: ok"
