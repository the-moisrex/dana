#!/usr/bin/env bash
# `.session.*` prompt commands: list/show/fork/revert over a stored conversation.
set -euo pipefail

prompt=$1

exec </dev/null

tmp=$(mktemp -d "${TMPDIR:-/tmp}/prompt-session.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
export PROMPT_STATE_DIR="$tmp/state"
export PROMPT_HISTORY_DIR="$tmp/state"
export XDG_CONFIG_HOME="$tmp/config"

fail() {
    echo "test_session: $*" >&2
    exit 1
}

# Build a three-turn chain session through the ACP agent so the stored record
# has real turn boundaries.
cat >"$tmp/make_session.py" <<'PY'
import json
import subprocess
import sys

prompt, cwd, out_file = sys.argv[1], sys.argv[2], sys.argv[3]
proc = subprocess.Popen([prompt, "--acp-agent", "--chain"], cwd=cwd,
                        stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)


def send(message):
    proc.stdin.write(json.dumps(message) + "\n")
    proc.stdin.flush()


def recv():
    line = proc.stdout.readline()
    if not line:
        raise SystemExit("agent closed stdout")
    return json.loads(line)


def response_for(request_id):
    while True:
        message = recv()
        if message.get("id") == request_id:
            return message


send({"jsonrpc": "2.0", "id": 1, "method": "initialize",
      "params": {"protocolVersion": 1, "clientCapabilities": {}}})
response_for(1)
send({"jsonrpc": "2.0", "id": 2, "method": "session/new", "params": {"cwd": cwd}})
session_id = response_for(2)["result"]["sessionId"]
for request_id, text in ((3, "one"), (4, "two"), (5, "three")):
    send({"jsonrpc": "2.0", "id": request_id, "method": "session/prompt",
          "params": {"sessionId": session_id,
                     "prompt": [{"type": "text", "text": text}]}})
    message = response_for(request_id)
    assert message["result"]["stopReason"] == "end_turn", message
proc.stdin.close()
proc.wait(timeout=10)
with open(out_file, "w", encoding="utf-8") as handle:
    handle.write(session_id)
PY
python3 "$tmp/make_session.py" "$prompt" "$tmp" "$tmp/session_id" || fail "could not create the test session"
session_id=$(cat "$tmp/session_id")
[ -n "$session_id" ] || fail "no session id was written"

# list --json includes the conversation.
"$prompt" .session.list --json >"$tmp/list.json" 2>/dev/null
python3 - "$tmp/list.json" "$session_id" <<'PY' || fail ".session.list did not include the session"
import json
import sys

items = json.load(open(sys.argv[1], encoding="utf-8"))
assert any(item["id"] == sys.argv[2] for item in items), items
PY

# With no SESSION argument, `.session.show` defaults to the current session
# (the terminal/cwd chain state the ACP agent just persisted).
(cd "$tmp" && "$prompt" .session.show --json >"$tmp/current.json" 2>/dev/null)
python3 - "$tmp/current.json" "$session_id" <<'PY' || fail ".session.show did not default to the current session"
import json
import sys

record = json.load(open(sys.argv[1], encoding="utf-8"))
assert record["id"] == sys.argv[2], record
assert [turn["text"] for turn in record["turns"]] == ["one", "two", "three"], record
PY

# show --json lists the three turns in order.
"$prompt" .session.show "$session_id" --json >"$tmp/show.json" 2>/dev/null
python3 - "$tmp/show.json" <<'PY' || fail ".session.show did not list the turns"
import json
import sys

record = json.load(open(sys.argv[1], encoding="utf-8"))
assert [turn["text"] for turn in record["turns"]] == ["one", "two", "three"], record
PY

# fork --at 3 keeps turns 1-2 and records provenance.
forked=$("$prompt" .session.fork "$session_id" --at 3 2>/dev/null)
[ -n "$forked" ] || fail ".session.fork printed no id"
[ "$forked" != "$session_id" ] || fail ".session.fork reused the source id"
"$prompt" .session.show "$forked" --json >"$tmp/forked.json" 2>/dev/null
python3 - "$tmp/forked.json" "$session_id" <<'PY' || fail "the fork has the wrong contents or provenance"
import json
import sys

record = json.load(open(sys.argv[1], encoding="utf-8"))
assert [turn["text"] for turn in record["turns"]] == ["one", "two"], record
assert record["fork_session_id"] == sys.argv[2], record
assert record["fork_boundary"], record
PY

# With no SESSION argument, `.session.fork` forks the current session.
default_fork=$(cd "$tmp" && "$prompt" .session.fork --at 2 2>/dev/null)
[ -n "$default_fork" ] || fail ".session.fork with no SESSION printed no id"
python3 - "$tmp/state/dana.db" "$default_fork" "$session_id" <<'PY' || fail ".session.fork did not default to the current session"
import json
import sqlite3
import sys

db = sqlite3.connect(sys.argv[1])
row = db.execute("SELECT metadata, fork_session_id FROM session WHERE id = ?", (sys.argv[2],)).fetchone()
db.close()
assert row is not None, row
assert row[1] == sys.argv[3], row
metadata = json.loads(row[0])
assert [turn["text"] for turn in metadata["turns"]] == ["one"], metadata
PY

# The source is untouched by the fork.
"$prompt" .session.show "$session_id" --json >"$tmp/source.json" 2>/dev/null
python3 - "$tmp/source.json" <<'PY' || fail "forking changed the source session"
import json
import sys

record = json.load(open(sys.argv[1], encoding="utf-8"))
assert len(record["turns"]) == 3, record
PY

# A head fork copies every turn and accepts a custom title.
head=$("$prompt" .session.fork "$session_id" --title "branch" --json 2>/dev/null)
python3 - "$head" <<'PY' || fail "head fork JSON is wrong"
import json
import sys

record = json.loads(sys.argv[1])
assert record["title"] == "branch", record
assert record["sessionId"], record
PY
head_id=$(python3 -c 'import json,sys; print(json.loads(sys.argv[1])["sessionId"])' "$head")
"$prompt" .session.show "$head_id" --json >"$tmp/head.json" 2>/dev/null
python3 - "$tmp/head.json" <<'PY' || fail "head fork did not copy all turns"
import json
import sys

record = json.load(open(sys.argv[1], encoding="utf-8"))
assert len(record["turns"]) == 3, record
assert record["title"] == "branch", record
PY

# dry-run reports without changing anything.
"$prompt" .session.revert "$session_id" --to 2 --dry-run >"$tmp/dry.out" 2>/dev/null
grep -q 'would revert' "$tmp/dry.out" || fail "dry-run did not report"
"$prompt" .session.show "$session_id" --json >"$tmp/after_dry.json" 2>/dev/null
python3 - "$tmp/after_dry.json" <<'PY' || fail "dry-run changed the session"
import json
import sys

record = json.load(open(sys.argv[1], encoding="utf-8"))
assert len(record["turns"]) == 3, record
PY

# revert --to 2 keeps only turn 1.
"$prompt" .session.revert "$session_id" --to 2 >/dev/null 2>&1
"$prompt" .session.show "$session_id" --json >"$tmp/reverted.json" 2>/dev/null
python3 - "$tmp/reverted.json" <<'PY' || fail "revert kept the wrong turns"
import json
import sys

record = json.load(open(sys.argv[1], encoding="utf-8"))
assert [turn["text"] for turn in record["turns"]] == ["one"], record
PY

# Reverting before turn 1 clears the stored conversation.
"$prompt" .session.revert "$session_id" --to 1 >/dev/null 2>&1
if "$prompt" .session.show "$session_id" >/dev/null 2>&1; then
    fail "reverting to turn 1 did not clear the session"
fi

# Validation errors.
if "$prompt" .session.fork "$forked" --at 1 >/dev/null 2>&1; then
    fail "forking before the first turn succeeded"
fi
if "$prompt" .session.revert "$forked" --to 99 >/dev/null 2>&1; then
    fail "reverting past the last turn succeeded"
fi
if "$prompt" .session.revert "$forked" >/dev/null 2>&1; then
    fail "reverting without --to succeeded"
fi

echo "test_session: all checks passed"
