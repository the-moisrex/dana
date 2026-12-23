#!/usr/bin/env bash
# End-to-end `.ai.*` sink rendering with an in-process API provider and a local
# HTTP stub (no network, no external child tool):
#   * a piped sink stays plain (no ANSI);
#   * a sink on a terminal renders styled output;
#   * the chain context gets the plain answer, not the styled stream;
#   * a dry run (--print-prompt) sends no request.
set -euo pipefail

prompt=$(realpath "$1")

# The dispatcher reads stdin whenever it is not a terminal. These tests
# never feed the script's own stdin, so detach it: a caller with an open
# pipe (a harness, `... | bash`) would otherwise block every invocation.
exec </dev/null
unset NO_COLOR

tmp=$(mktemp -d "${TMPDIR:-/tmp}/prompt-ai-sink.XXXXXX")
trap 'kill "${server_pid:-}" 2>/dev/null || true; rm -rf "$tmp"' EXIT

fail() {
    echo "test_ai_sink: $*" >&2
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
        with open(log_file, "a", encoding="utf-8") as handle:
            handle.write(body.decode("utf-8", "replace") + "\n")
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.send_header("Cache-Control", "no-cache")
        self.send_header("Connection", "close")
        self.end_headers()
        for event in (
            {"choices": [{"delta": {"content": "**bold** and `code`\n"}}]},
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

# --- piped: plain output, no ANSI ---------------------------------------
piped=$(printf 'note' | "$prompt" .note hi .ai.openai.plain --no-thinking 2>/dev/null)
[[ $piped == *'bold'* && $piped == *'code'* ]] || fail "piped chain did not get the answer: $piped"
[[ $piped != *$'\x1b'* ]] || fail "piped chain emitted ANSI escapes"

# The chain context is the plain answer, so a following .note still sees it.
chained=$(printf 'note' | "$prompt" .note hi .ai.openai.plain --no-thinking .note after 2>/dev/null)
[[ $chained == *'bold'* && $chained == *'after'* ]] || fail "chained sink lost context: $chained"

# --- terminal: styled output --------------------------------------------
tty_out=$(python3 - "$prompt" "$tmp" <<'PY'
import fcntl
import os
import pty
import struct
import subprocess
import sys
import termios

prompt, tmp = sys.argv[1], sys.argv[2]
env = os.environ.copy()
env.pop("NO_COLOR", None)
env["TERM"] = "xterm-256color"
master, slave = pty.openpty()
fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack("HHHH", 40, 120, 0, 0))
proc = subprocess.Popen([prompt, ".note", "hi", ".ai.openai.build", "--no-thinking", "--max-turns", "1"],
                        cwd=tmp, stdin=subprocess.DEVNULL, stdout=slave,
                        stderr=slave, env=env)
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
[[ $tty_out == *'bold'* ]] || fail "terminal sink lost the answer"

# --- dry runs send no request -------------------------------------------
before=$(wc -l <"$tmp/log" 2>/dev/null || echo 0)
dry=$(printf 'the context' | "$prompt" .ai.openai.plain --print-prompt --no-thinking 2>/dev/null)
[[ $dry == *'the context'* ]] || fail "sink --print-prompt: $dry"
after=$(wc -l <"$tmp/log" 2>/dev/null || echo 0)
[[ $before -eq $after ]] || fail "--print-prompt made a request"

echo "test_ai_sink: ok"
