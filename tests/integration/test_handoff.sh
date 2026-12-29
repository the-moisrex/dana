#!/usr/bin/env bash
# End-to-end `.handoff`: turn a saved AI conversation into a bounded transcript
# document for a new agent.
set -euo pipefail

prompt=$(realpath "$1")

exec </dev/null

tmp=$(mktemp -d "${TMPDIR:-/tmp}/prompt-handoff.XXXXXX")
trap 'kill "${server_pid:-}" 2>/dev/null || true; rm -rf "$tmp"' EXIT

fail() {
    echo "test_handoff: $*" >&2
    exit 1
}

export PROMPT_STATE_DIR="$tmp/state"
export PROMPT_HISTORY_DIR="$tmp/history"

cat >"$tmp/server.py" <<'PY'
import json
import sys
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

port_file, log_file = sys.argv[1], sys.argv[2]


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *args):
        pass

    def _body(self):
        length = int(self.headers.get("Content-Length") or 0)
        return self.rfile.read(length) if length else b""

    def do_POST(self):
        body = self._body()
        text = body.decode("utf-8", "replace")
        with open(log_file, "a", encoding="utf-8") as handle:
            handle.write(text + "\n")
        try:
            request = json.loads(text or "{}")
        except Exception:
            request = {}
        last_user = ""
        for message in reversed(request.get("messages") or []):
            if isinstance(message, dict) and message.get("role") == "user":
                content = message.get("content")
                if isinstance(content, list):
                    last_user = "".join(str(p.get("text", "")) for p in content if isinstance(p, dict))
                else:
                    last_user = str(content or "")
                break
        content = "answer to " + last_user.strip()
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

python3 "$tmp/server.py" "$tmp/port" "$tmp/log" &
server_pid=$!
for _ in $(seq 1 100); do
    [[ -s "$tmp/port" ]] && break
    sleep 0.05
done
[[ -s "$tmp/port" ]] || fail "the stub server did not start"
base="http://127.0.0.1:$(cat "$tmp/port")"
export OPENAI_BASE_URL="$base" OPENAI_API_KEY=test OPENAI_MODEL=stub-model

# --- build a two-turn conversation --------------------------------------
"$prompt" .note "first question" .ai.openai.plain --no-thinking >/dev/null 2>&1
"$prompt" .note "second question" .ai.reply --no-thinking >/dev/null 2>&1

# --- standalone handoff renders the saved transcript --------------------
out=$("$prompt" .handoff 2>/dev/null)
[[ $out == *"# Handoff from openai"* ]] || fail "handoff header: $out"
[[ $out == *"### User"* && $out == *"### Assistant"* ]] || fail "handoff roles: $out"
[[ $out == *"first question"* ]] || fail "handoff lost the first task: $out"
[[ $out == *"answer to first question"* ]] || fail "handoff lost the first answer: $out"
[[ $out == *"second question"* ]] || fail "handoff lost the second turn: $out"
[[ $out == *"answer to second question"* ]] || fail "handoff lost the second answer: $out"
[[ $out == *"## Next step"* ]] || fail "handoff has no next step section: $out"
[[ $out == *"Continue from where the previous conversation stopped."* ]] || fail "handoff default next step: $out"

# --- chain dedupe: the previous answer becomes the transcript, the note becomes next step
chained=$("$prompt" .note "third question" .ai.reply --no-thinking .note "build it" .handoff 2>/dev/null)
[[ $chained == *"## Next step"*"build it"* ]] || fail "handoff next step did not use the trailing note: $chained"
[[ $chained == *"third question"* ]] || fail "handoff missed the newly saved turn: $chained"
if grep -q "answer to third question" <(sed -n '/## Next step/,$p' <<<"$chained"); then
    fail "handoff duplicated the previous answer in the next step: $chained"
fi

# --- explicit provider and bounding -------------------------------------
bounded=$("$prompt" .handoff --provider openai --max-bytes 400 2>/dev/null)
bytes=$(printf '%s' "$bounded" | wc -c)
[[ $bytes -le 400 ]] || fail "handoff exceeded --max-bytes: $bytes"
[[ $bounded == *"# Handoff from openai"* ]] || fail "bounded handoff lost the header"
[[ $bounded == *"omitted"* ]] || fail "bounded handoff did not mark omitted turns: $bounded"

# --- missing provider chat fails clearly --------------------------------
set +e
"$prompt" .handoff --provider gap >/dev/null 2>"$tmp/missing.err"
status=$?
set -e
[[ $status -eq 1 ]] || fail "missing chat should exit 1 (got $status)"
grep -q 'no chat in this terminal' "$tmp/missing.err" || fail "missing chat message: $(cat "$tmp/missing.err")"

# --- a debate marker is rejected with a hint ----------------------------
db="$PROMPT_STATE_DIR/dana.db"
sqlite3 "$db" "INSERT INTO kv(key, value, time_created, time_updated) VALUES('ai/last/terminal/sid-9999_tty--dev-pts-99', 'debate', strftime('%s','now'), strftime('%s','now')) ON CONFLICT(key) DO UPDATE SET value=excluded.value, time_updated=excluded.time_updated;"
set +e
PROMPT_TERMINAL_SID=9999 PROMPT_TERMINAL_TTY=/dev/pts/99 "$prompt" .handoff >/dev/null 2>"$tmp/debate.err"
status=$?
set -e
[[ $status -eq 2 ]] || fail "debate-last should exit 2 (got $status)"
grep -q 'was a debate' "$tmp/debate.err" || fail "debate message: $(cat "$tmp/debate.err")"

# --- legacy ai_conversation rows migrate into session/message -----------
legacy_state="$tmp/legacy-state"
mkdir -p "$legacy_state"
PROMPT_STATE_DIR="$legacy_state" "$prompt" .note seed >/dev/null 2>&1
legacy_db="$legacy_state/dana.db"
sqlite3 "$legacy_db" "PRAGMA user_version=3;
CREATE TABLE ai_conversation (provider TEXT NOT NULL, scope TEXT NOT NULL, kind TEXT NOT NULL, data TEXT NOT NULL, time_created INTEGER NOT NULL, time_updated INTEGER NOT NULL, PRIMARY KEY (provider, scope, kind));
INSERT INTO ai_conversation VALUES('openai','global','conversation','{\"conversation_id\":\"c1\",\"model\":\"m1\",\"updated\":9999999999,\"history\":[{\"role\":\"user\",\"text\":\"legacy question\"},{\"role\":\"assistant\",\"text\":\"legacy answer\"}],\"messages\":[],\"resume\":{},\"catalog\":\"\"}',strftime('%s','now'),strftime('%s','now'));"
legacy_out=$(PROMPT_STATE_DIR="$legacy_state" "$prompt" .handoff --any openai 2>/dev/null)
[[ $legacy_out == *"legacy question"* ]] || fail "migrated conversation lost the user turn: $legacy_out"
[[ $legacy_out == *"legacy answer"* ]] || fail "migrated conversation lost the assistant turn: $legacy_out"
[[ $(sqlite3 "$legacy_db" "PRAGMA user_version;") == 4 ]] || fail "legacy DB did not migrate to schema 4"
[[ -z $(sqlite3 "$legacy_db" "SELECT name FROM sqlite_master WHERE type='table' AND name='ai_conversation';") ]] \
    || fail "legacy ai_conversation table was not retired"

echo "test_handoff: ok"
