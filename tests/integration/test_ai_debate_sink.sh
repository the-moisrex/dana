#!/usr/bin/env bash
# End-to-end `.ai.debate` sink with in-process API providers and a local HTTP
# stub (no network, no external child tool):
#   * the accumulated chain text becomes the debate question;
#   * the provider names and debate flags are forwarded;
#   * the styled stream stays display-only and the chain gets the plain answer;
#   * a terminal sink renders styled output;
#   * --print-prompt is a dry run.
set -euo pipefail

prompt=$(realpath "$1")

# The dispatcher reads stdin whenever it is not a terminal. These tests
# never feed the script's own stdin, so detach it: a caller with an open
# pipe (a harness, `... | bash`) would otherwise block every invocation.
exec </dev/null
unset NO_COLOR

tmp=$(mktemp -d "${TMPDIR:-/tmp}/prompt-ai-debate.XXXXXX")
trap 'kill "${server_pid:-}" 2>/dev/null || true; rm -rf "$tmp"' EXIT

fail() {
    echo "test_ai_debate_sink: $*" >&2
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
            body = json.dumps({"data": [{"id": "model-a"}, {"id": "model-b"}]}).encode()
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
        if "model-a" in model:
            content = "**answer-a**"
        elif "model-b" in model:
            content = "**answer-b**"
        else:
            content = "**answer-?**"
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

debate=(.ai.debate openai gap-api --rounds 1 --new --no-thinking
    --base-url "$base" --api-key test -m openai=model-a -m gap-api=model-b)

# --- piped: plain context, no ANSI --------------------------------------
piped=$("$prompt" .note question "${debate[@]}" .note after 2>"$tmp/piped.err")
[[ $piped == *'**answer-b**'* ]] || fail "chain did not get the debate answer: $piped"
[[ $piped == *'after'* ]] || fail "chain lost the trailing note: $piped"
[[ $piped != *$'\x1b'* ]] || fail "piped chain emitted ANSI escapes"
[[ $piped != *'STYLED'* ]] || fail "chain got the styled stream as context"

python3 - "$tmp/log" <<'PY' || fail "debate requests are wrong"
import json
import sys

records = [json.loads(line) for line in open(sys.argv[1], encoding="utf-8") if line.strip()]
assert len(records) == 2, len(records)


def last_user(body):
    for message in reversed(body.get("messages") or []):
        if isinstance(message, dict) and message.get("role") == "user":
            content = message.get("content")
            if isinstance(content, list):
                return "".join(str(part.get("text", "")) for part in content if isinstance(part, dict))
            return str(content)
    return ""


assert records[0].get("model") == "model-a", records[0]
assert records[1].get("model") == "model-b", records[1]
assert last_user(records[0]).strip() == "question", last_user(records[0])
assert "Another AI said:" in last_user(records[1]), last_user(records[1])
assert "**answer-a**" in last_user(records[1]), last_user(records[1])
PY

# --- terminal: styled output --------------------------------------------
tty_out=$(python3 - "$prompt" "$tmp" "$base" <<'PY'
import fcntl
import os
import pty
import struct
import subprocess
import sys
import termios

prompt, tmp, base = sys.argv[1], sys.argv[2], sys.argv[3]
env = os.environ.copy()
env.pop("NO_COLOR", None)
env["TERM"] = "xterm-256color"
master, slave = pty.openpty()
fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack("HHHH", 40, 120, 0, 0))
proc = subprocess.Popen(
    [prompt, ".note", "question", ".ai.debate", "openai", "gap-api",
     "--rounds", "1", "--new", "--no-thinking", "--base-url", base,
     "--api-key", "test", "-m", "openai=model-a", "-m", "gap-api=model-b"],
    cwd=tmp, stdin=subprocess.DEVNULL, stdout=slave, stderr=slave, env=env)
os.close(slave)
chunks = []
while True:
    try:
        data = os.read(master, 4096)
    except OSError:
        break
    if not data:
        break
    chunks.append(data)
proc.wait()
os.close(master)
sys.stdout.write(b"".join(chunks).decode(errors="replace"))
PY
)
[[ $tty_out == *$'\x1b'* ]] || fail "terminal sink did not style its output"
[[ $tty_out == *'answer-b'* ]] || fail "terminal sink lost the answer"

# --- dry runs send no request -------------------------------------------
: >"$tmp/log"
dry=$("$prompt" .note hi .ai.debate openai gap-api --print-prompt 2>/dev/null)
[[ $dry == *'hi'* ]] || fail "--print-prompt: $dry"
[[ $dry == *'# turn 1'* ]] || fail "--print-prompt did not print the plan: $dry"
[[ ! -s "$tmp/log" ]] || fail "--print-prompt made a request"

echo "test_ai_debate_sink: ok"
