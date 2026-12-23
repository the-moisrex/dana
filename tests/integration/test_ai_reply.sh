#!/usr/bin/env bash
# End-to-end `.ai.reply` with in-process API providers and a local HTTP stub:
#   * the provider is inferred from this terminal's saved chats;
#   * `-c --reply --terminal-scope` resumes exactly that terminal's chat, not
#     another terminal's;
#   * `--any` falls back to the global chat;
#   * right after an AI sink only the newly appended text is sent;
#   * a missing chat and a debate-last marker fail with a clear message.
set -euo pipefail

prompt=$(realpath "$1")

# The dispatcher reads stdin whenever it is not a terminal. These tests
# never feed the script's own stdin, so detach it: a caller with an open
# pipe (a harness, `... | bash`) would otherwise block every invocation.
exec </dev/null

tmp=$(mktemp -d "${TMPDIR:-/tmp}/prompt-ai-reply.XXXXXX")
trap 'kill "${server_pid:-}" 2>/dev/null || true; rm -rf "$tmp"' EXIT

fail() {
    echo "test_ai_reply: $*" >&2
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

    def do_GET(self):
        if self.path.endswith("/models"):
            body = json.dumps({"data": [{"id": "gap-model"}, {"id": "dseek-model"}]}).encode()
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
            return
        self.send_response(404)
        self.send_header("Content-Length", "0")
        self.end_headers()

    def do_POST(self):
        body = self._body()
        text = body.decode("utf-8", "replace")
        with open(log_file, "a", encoding="utf-8") as handle:
            handle.write(text + "\n")
        try:
            request = json.loads(text or "{}")
        except Exception:
            request = {}
        model = str(request.get("model") or "")
        if "gap" in model:
            content = "answer[gap]"
        elif "dseek" in model:
            content = "answer[dseek]"
        else:
            content = "answer[?]"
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

export GAPGPT_BASE_URL="$base" GAPGPT_API_KEY=test GAPGPT_MODEL=gap-model
export DEEPSEEK_BASE_URL="$base" DEEPSEEK_API_KEY=test DEEPSEEK_MODEL=dseek-model

term_a() { PROMPT_TERMINAL_SID=1111 PROMPT_TERMINAL_TTY=/dev/pts/11 "$@"; }
term_b() { PROMPT_TERMINAL_SID=2222 PROMPT_TERMINAL_TTY=/dev/pts/22 "$@"; }
term_c() { PROMPT_TERMINAL_SID=7777 PROMPT_TERMINAL_TTY=/dev/pts/77 "$@"; }
term_d() { PROMPT_TERMINAL_SID=9999 PROMPT_TERMINAL_TTY=/dev/pts/99 "$@"; }

# --- two terminals, two providers ---------------------------------------
term_a "$prompt" .note first .ai.gap.plain >/dev/null 2>&1
term_b "$prompt" .note second .ai.dseek.plain >/dev/null 2>&1

out=$(term_a "$prompt" .note "reply a" .ai.reply 2>/dev/null)
[[ $out == *'answer[gap]'* ]] || fail "terminal A reply did not answer: $out"
term_b "$prompt" .note "reply b" .ai.reply >/dev/null 2>&1

# The globally newest chat (terminal B's dseek) is used by --any.
term_c "$prompt" .note global .ai.reply --any >/dev/null 2>&1

# An explicit provider in terminal A must not borrow terminal B's dseek chat.
set +e
term_a "$prompt" .note explicit .ai.reply dseek >/dev/null 2>"$tmp/explicit.err"
status=$?
set -e
[ "$status" -eq 1 ] || fail "explicit provider without a terminal chat should exit 1 (got $status)"
grep -q 'no chat in this terminal' "$tmp/explicit.err" || fail "explicit provider error: $(cat "$tmp/explicit.err")"

# Same chain: the previous answer is dropped, only the new note is sent.
term_a "$prompt" .note x .ai.gap.plain .note "only this" .ai.reply >/dev/null 2>&1

python3 - "$tmp/log" <<'PY' || fail "reply provider/resume selection is wrong"
import json
import sys

records = [json.loads(line) for line in open(sys.argv[1], encoding="utf-8") if line.strip()]


def last_user(body):
    for message in reversed(body.get("messages") or []):
        if isinstance(message, dict) and message.get("role") == "user":
            content = message.get("content")
            if isinstance(content, list):
                return "".join(str(part.get("text", "")) for part in content if isinstance(part, dict))
            return str(content)
    return ""


def text_of(body):
    return json.dumps(body.get("messages") or [])


assert len(records) == 7, len(records)
assert [record.get("model") for record in records] == [
    "gap-model", "dseek-model", "gap-model", "dseek-model", "dseek-model", "gap-model", "gap-model"
], [record.get("model") for record in records]
assert [last_user(record).strip() for record in records] == [
    "first", "second", "reply a", "reply b", "global", "x", "only this"
], [last_user(record) for record in records]
assert "first" in text_of(records[2]) and "answer[gap]" in text_of(records[2]), records[2]
assert "second" in text_of(records[3]) and "answer[dseek]" in text_of(records[3]), records[3]
assert "reply b" in text_of(records[4]) and "answer[dseek]" in text_of(records[4]), records[4]
assert "x" in text_of(records[6]) and "answer[gap]" in text_of(records[6]), records[6]
PY

# --- failures ------------------------------------------------------------
set +e
term_d "$prompt" .note hi .ai.reply >/dev/null 2>"$tmp/no-chat.err"
status=$?
set -e
[ "$status" -eq 1 ] || fail "missing chat should exit 1 (got $status)"
grep -q 'no AI chat' "$tmp/no-chat.err" || fail "missing chat message: $(cat "$tmp/no-chat.err")"

term_a "$prompt" .note hi .ai.gap.plain .ai.reply >/dev/null 2>"$tmp/nothing.err" || true
grep -q 'nothing new to send' "$tmp/nothing.err" || fail "empty reply message: $(cat "$tmp/nothing.err")"

db="$PROMPT_STATE_DIR/dana.db"
sqlite3 "$db" "INSERT INTO kv(key, value, time_created, time_updated) VALUES('ai/last/terminal/sid-9999_tty--dev-pts-99', 'debate', strftime('%s','now'), strftime('%s','now')) ON CONFLICT(key) DO UPDATE SET value=excluded.value, time_updated=excluded.time_updated;"
set +e
term_d "$prompt" .note hi .ai.reply >/dev/null 2>"$tmp/debate.err"
status=$?
set -e
[ "$status" -eq 2 ] || fail "debate-last should exit 2 (got $status)"
grep -q 'was a debate' "$tmp/debate.err" || fail "debate message: $(cat "$tmp/debate.err")"

echo "test_ai_reply: ok"
