#!/usr/bin/env bash
# End-to-end native API providers: `ai.cli` and the `.ai.*` sinks speak the
# OpenAI-compatible protocol to a local stub (no network, no key).
set -euo pipefail

prompt=$1

# The dispatcher reads stdin whenever it is not a terminal. These tests
# never feed the script's own stdin, so detach it: a caller with an open
# pipe (a harness, `... | bash`) would otherwise block every invocation.
exec </dev/null

cli=$2
tmp=$(mktemp -d "${TMPDIR:-/tmp}/prompt-ai-native.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
# Keep conversation state out of the real user state directory.
export PROMPT_STATE_DIR="$tmp/state"

fail() {
    echo "test_ai_native: $*" >&2
    exit 1
}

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
            payload = {"data": [
                {"id": "stub-model", "name": "Stub Model", "context_length": 8192,
                 "pricing": {"prompt": "0.000001", "completion": "0.000002"}},
                {"id": "embed-model", "type": "embedding"},
            ]}
            body = json.dumps(payload).encode()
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
        with open(log_file, "a", encoding="utf-8") as handle:
            handle.write(body.decode("utf-8", "replace") + "\n")
        if not self.path.endswith("/chat/completions"):
            self.send_response(404)
            self.send_header("Content-Length", "0")
            self.end_headers()
            return
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.send_header("Cache-Control", "no-cache")
        self.send_header("Connection", "close")
        self.end_headers()
        try:
            request = json.loads(body.decode("utf-8", "replace") or "{}")
        except Exception:
            request = {}
        messages = request.get("messages") or []
        has_tools = bool(request.get("tools"))
        has_tool_result = any(isinstance(m, dict) and m.get("role") == "tool" for m in messages)
        last_user = ""
        for message in reversed(messages):
            if isinstance(message, dict) and message.get("role") == "user":
                last_user = str(message.get("content") or "")
                break
        incomplete = False
        continued = any(
            isinstance(m, dict) and m.get("role") == "assistant" and "part one" in str(m.get("content") or "")
            for m in messages
        )
        if "OUTPUT_LIMIT" in last_user and not continued:
            # First attempt: a partial answer that hits the output cap.
            events = [
                {"choices": [{"delta": {"content": "part one "}}]},
                {"choices": [{"delta": {}, "finish_reason": "length"}]},
            ]
        elif continued:
            events = [
                {"choices": [{"delta": {"content": "part two"}}]},
                {"choices": [{"delta": {}, "finish_reason": "stop"}]},
            ]
        elif has_tools and not has_tool_result and "INCOMPLETE_STREAM" in last_user:
            # A call fragment with no terminal signal: the adapter must refuse it.
            incomplete = True
            events = [
                {"choices": [{"delta": {"tool_calls": [
                    {"index": 0, "id": "call_bad", "type": "function",
                     "function": {"name": "glob", "arguments": "{\"pattern\":"}}]}}]},
            ]
        elif has_tools and not has_tool_result and "API_FRAMING" in last_user:
            events = [
                {"choices": [{"delta": {"tool_calls": [
                    {"index": 0, "id": "call_api", "type": "function",
                     "function": {"name": "read", "arguments": "{\"file\":\"api.txt\"}"}}]}}]},
                {"choices": [{"delta": {}, "finish_reason": "tool_calls"}]},
            ]
        elif has_tools and not has_tool_result:
            # Native transport: a fragmented call, then a terminal finish_reason.
            events = [
                {"choices": [{"delta": {"tool_calls": [
                    {"index": 0, "id": "call_1", "type": "function",
                     "function": {"name": "glob", "arguments": ""}}]}}]},
                {"choices": [{"delta": {"tool_calls": [
                    {"index": 0, "function": {"arguments": "{\"pattern\":"}}]}}]},
                {"choices": [{"delta": {"tool_calls": [
                    {"index": 0, "function": {"arguments": "\"*.txt\"}"}}]}}]},
                {"choices": [{"delta": {}, "finish_reason": "tool_calls"}]},
            ]
        elif has_tools and has_tool_result:
            events = [
                {"choices": [{"delta": {"content": "native loop done"}}]},
                {"choices": [{"delta": {}, "finish_reason": "stop"}]},
            ]
        else:
            events = [
                {"choices": [{"delta": {"reasoning_content": "thinking "}}]},
                {"choices": [{"delta": {"content": "hello "}}]},
                {"choices": [{"delta": {"content": "from stub"}}]},
                {"usage": {"prompt_tokens": 3, "completion_tokens": 4}},
            ]
        for event in events:
            self.wfile.write(("data: " + json.dumps(event) + "\n\n").encode())
            self.wfile.flush()
        if not incomplete:
            self.wfile.write(b"data: [DONE]\n\n")
            self.wfile.flush()

server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
with open(port_file, "w", encoding="utf-8") as handle:
    handle.write(str(server.server_address[1]))
threading.Thread(target=server.serve_forever, daemon=True).start()
try:
    threading.Event().wait()
except KeyboardInterrupt:
    pass
PY

python3 "$tmp/server.py" "$tmp/port" "$tmp/bodies.log" &
server_pid=$!
trap 'kill "$server_pid" 2>/dev/null || true; rm -rf "$tmp"' EXIT

for _ in $(seq 1 100); do
    [[ -s "$tmp/port" ]] && break
    sleep 0.05
done
[[ -s "$tmp/port" ]] || fail "the stub server did not start"
port=$(cat "$tmp/port")
base="http://127.0.0.1:$port"

# --- ai.cli: a plain turn, reasoning on stderr, JSON events ---------------
out=$("$cli" openai --base-url "$base" --api-key test -m stub-model --no-thinking "say hi" 2>"$tmp/err")
[[ $out == *"hello from stub"* ]] || fail "ai.cli answer: $out"
grep -q '\[usage\]' "$tmp/err" || fail "ai.cli did not report usage"

json=$("$cli" openai --base-url "$base" --api-key test -m stub-model --json "say hi" 2>/dev/null)
[[ $json == *'"kind": "text"'* ]] || fail "ai.cli --json text event"
[[ $json == *'"kind": "done"'* ]] || fail "ai.cli --json done event"

# --- an output-limit finish continues the same answer ---------------------
continued=$("$cli" openai --base-url "$base" --api-key test -m stub-model --no-thinking "OUTPUT_LIMIT" 2>/dev/null)
[[ $continued == *"part one "*"part two"* ]] || fail "output-limit continuation: $continued"

# --- --list, --print-session, --print-prompt -----------------------------
models=$("$cli" openai --base-url "$base" --api-key test --list)
[[ $models == *"stub-model"* ]] || fail "--list: $models"
[[ $models == *"ctx 8192"* ]] || fail "--list context: $models"
[[ $models == *"embed-model"* ]] && fail "--list kept an embedding model"

session=$("$cli" openai --base-url "$base" --api-key test -m stub-model --print-session)
[[ $session == *'"reachable": true'* ]] || fail "--print-session: $session"
[[ $session == *'"stub-model"'* ]] || fail "--print-session model: $session"

printed=$("$cli" openai --base-url "$base" --api-key test -m stub-model --print-prompt "raw prompt")
[[ $printed == "raw prompt" ]] || fail "--print-prompt: $printed"

# --- --prompt-file is refused (no upload endpoint) -----------------------
set +e
"$cli" openai --base-url "$base" --api-key test -m stub-model --prompt-file "x" >/dev/null 2>"$tmp/refused"
status=$?
set -e
[[ $status -eq 2 ]] || fail "--prompt-file exit status $status"
grep -q 'no upload endpoint' "$tmp/refused" || fail "--prompt-file message"

# --- -c replays the transcript -------------------------------------------
: >"$tmp/bodies.log"
"$cli" openai --base-url "$base" --api-key test -m stub-model --no-thinking "first turn" >/dev/null 2>&1
"$cli" openai --base-url "$base" --api-key test -m stub-model --no-thinking -c "second turn" >/dev/null 2>&1
second=$(tail -n 1 "$tmp/bodies.log")
[[ $second == *'"first turn"'* ]] || fail "-c did not replay the first turn: $second"
[[ $second == *'"hello from stub"'* ]] || fail "-c did not replay the answer: $second"
[[ $second == *'"second turn"'* ]] || fail "-c missed the new turn"

# --- the sink runs in-process and keeps the plain answer -----------------
sink=$(printf 'note' | "$prompt" .note "say hi" .ai.openai.plain --base-url "$base" --api-key test -m stub-model --no-thinking 2>/dev/null)
[[ $sink == *"hello from stub"* ]] || fail "sink answer: $sink"
[[ $sink != *$'\x1b'* ]] || fail "sink emitted ANSI escapes when piped"

# The sink's chain context is the plain answer, so a following .note sees it.
chained=$(printf 'x' | "$prompt" .note "say hi" .ai.openai.plain --base-url "$base" --api-key test -m stub-model --no-thinking .note "after" 2>/dev/null)
[[ $chained == *"hello from stub"* ]] || fail "chained sink lost the answer"
[[ $chained == *"after"* ]] || fail "chained sink lost the trailing note"

# --- the sink's --print-prompt is a dry run ------------------------------
dry=$(printf 'the context' | "$prompt" .ai.openai.plain --print-prompt 2>/dev/null)
[[ $dry == "the context" ]] || fail "sink --print-prompt: $dry"

# --- native tool calls: execute, then feed the result back as a tool message
: >"$tmp/bodies.log"
loop=$(printf 'find the text files' | "$prompt" .note "find the text files" .ai.openai.build \
    --base-url "$base" --api-key test -m stub-model --no-thinking --max-turns 3 2>"$tmp/loop.err")
[[ $loop == *"native loop done"* ]] || fail "native loop answer: $loop"
# Progress: the call is announced before it runs, so a long call is visible.
grep -q '⚙ glob' "$tmp/loop.err" || fail "native loop did not report the tool start: $(cat "$tmp/loop.err")"
grep -q '"role":"tool"' "$tmp/bodies.log" || fail "native loop did not send a tool message: $(cat "$tmp/bodies.log")"
grep -q '"tool_call_id":"call_1"' "$tmp/bodies.log" || fail "native loop lost the call id"
grep -q '"tool_calls"' "$tmp/bodies.log" || fail "native loop did not replay the assistant tool_calls"
# The advertised tool must actually run: a snapshot fingerprint mismatch would
# feed back an `unavailable` result instead of the glob output.
grep -q 'is not available in this session' "$tmp/bodies.log" \
    && fail "native loop rejected an advertised tool: $(cat "$tmp/bodies.log")"
grep -q 'changed since the catalog snapshot' "$tmp/bodies.log" \
    && fail "native loop saw a stale catalog snapshot: $(cat "$tmp/bodies.log")"
# The call text must not be duplicated into the transcript as prose.
grep -q '"content":"glob"' "$tmp/bodies.log" && fail "native loop replayed the call as text"
# Native mode feeds results back as structured tool messages only; no text
# `### Tool:` blocks are sent as a new user turn.
python3 - "$tmp/bodies.log" <<'PY' || fail "native loop sent tool results as text"
import json, sys
with open(sys.argv[1], encoding="utf-8") as handle:
    bodies = [json.loads(line) for line in handle if line.strip()]
assert len(bodies) >= 2, bodies
messages = bodies[1].get("messages") or []
assert messages and messages[-1].get("role") == "tool", messages[-1]
assert not any(isinstance(m, dict) and "### Tool:" in str(m.get("content") or "") for m in messages), messages
PY
# The agent prompt travels as a system message, not folded into the user turn.
python3 - "$tmp/bodies.log" <<'PY' || fail "native loop did not split system and user"
import json, sys
with open(sys.argv[1], encoding="utf-8") as handle:
    body = json.loads(handle.readline())
messages = body.get("messages") or []
system = [m for m in messages if isinstance(m, dict) and m.get("role") == "system"]
user = [m for m in messages if isinstance(m, dict) and m.get("role") == "user"]
assert system and "# Agent" in (system[0].get("content") or ""), "system part is missing the agent prompt"
assert user and "# Agent" not in (user[-1].get("content") or ""), "user turn repeats the agent prompt"
PY

# --- API-mode file framing: inner headers omitted, details in attributes ---
prompt_abs=$prompt
case "$prompt_abs" in
    /*) ;;
    *) prompt_abs="$(pwd)/$prompt_abs" ;;
esac
printf 'alpha\nbeta\n' >"$tmp/api.txt"
: >"$tmp/bodies.log"
(cd "$tmp" && printf 'API_FRAMING' | PROMPT_STATE_DIR="$tmp/api-state" "$prompt_abs" .note "API_FRAMING" \
    .ai.openai.build --base-url "$base" --api-key test -m stub-model --no-thinking --max-turns 3 \
    >/dev/null 2>"$tmp/api.err")
python3 - "$tmp/bodies.log" <<'PY' || fail "API-mode file framing"
import json, sys
with open(sys.argv[1], encoding="utf-8") as handle:
    bodies = [json.loads(line) for line in handle if line.strip()]
messages = [m for body in bodies for m in (body.get("messages") or [])
            if isinstance(m, dict) and m.get("role") == "tool"]
assert messages, bodies
content = messages[-1].get("content") or ""
assert '<file name="api.txt" lines="1-2">' in content, content
assert 'Read file api.txt' not in content, content
assert '1: alpha' in content, content
PY

# --- native resume: the structured transcript survives a fresh process -----
# The previous loop persisted the assistant `tool_calls` and the `role: tool`
# result. A new process with -c must replay them, not lose the turn or re-run it.
db="$PROMPT_STATE_DIR/dana.db"
[[ -s "$db" ]] || fail "native loop did not persist conversation state"
state_data=$(sqlite3 "$db" "SELECT metadata FROM session WHERE id='ai/openai/global';")
[[ -n "$state_data" ]] || fail "native loop did not persist conversation state"
[[ $state_data == *'"provider_state"'* ]] || fail "state has no provider metadata: $state_data"
state_messages=$(sqlite3 "$db" "SELECT data FROM message WHERE session_id='ai/openai/global' ORDER BY seq;")
[[ $state_messages == *'"tool_call_id":"call_1"'* ]] || fail "state lost the tool result: $state_messages"
legacy=$(sqlite3 "$db" "SELECT name FROM sqlite_master WHERE type='table' AND name='ai_conversation';")
[[ -z $legacy ]] || fail "ai_conversation table should be retired"
: >"$tmp/bodies.log"
resumed=$(printf 'continue' | "$prompt" .note "continue" .ai.openai.build \
    --base-url "$base" --api-key test -m stub-model --no-thinking --max-turns 2 -c 2>"$tmp/resume.err")
[[ $resumed == *"native loop done"* ]] || fail "resume answer: $resumed"
resume_body=$(tail -n 1 "$tmp/bodies.log")
[[ $resume_body == *'"tool_call_id":"call_1"'* ]] \
    || fail "resume lost the persisted tool result: $resume_body"
[[ $resume_body == *'"tool_calls"'* ]] \
    || fail "resume lost the persisted assistant tool_calls: $resume_body"
[[ $resume_body == *'find the text files'* ]] \
    || fail "resume lost the earlier user turn: $resume_body"

# --- an incomplete native stream dispatches no tool and never falls back ---
: >"$tmp/bodies.log"
set +e
printf 'INCOMPLETE_STREAM' | "$prompt" .note "INCOMPLETE_STREAM" .ai.openai.build \
    --base-url "$base" --api-key test -m stub-model --no-thinking --max-turns 2 \
    >"$tmp/incomplete.out" 2>"$tmp/incomplete.err"
status=$?
set -e
[[ $status -ne 0 ]] || fail "an incomplete native stream was accepted"
grep -q 'native tool calls were incomplete' "$tmp/incomplete.err" \
    || fail "incomplete stream error missing: $(cat "$tmp/incomplete.err")"
grep -q '"role":"tool"' "$tmp/bodies.log" && fail "incomplete stream dispatched a tool"
grep -q 'glob' "$tmp/incomplete.out" && fail "incomplete stream fell back to text parsing"

# --- chain mode forwards tool progress to the editor ---------------------
# The ACP chain agent runs `.ai.*` as a child process. The child reports each
# tool call over the ask bridge, so the editor sees structured tool updates
# instead of only the final answer.
cat >"$tmp/chain_progress.py" <<'PY'
import json
import subprocess
import sys

prompt, cwd, base = sys.argv[1], sys.argv[2], sys.argv[3]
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
text = (f'.note "find the text files" .ai.openai.build --base-url {base} --api-key test '
        "-m stub-model --no-thinking --max-turns 3")
send({"jsonrpc": "2.0", "id": 3, "method": "session/prompt",
      "params": {"sessionId": session_id,
                 "prompt": [{"type": "text", "text": text}]}})
updates = []
while True:
    message = recv()
    if message.get("id") == 3:
        assert message["result"]["stopReason"] == "end_turn", message
        break
    if message.get("method") == "session/update":
        updates.append(message["params"]["update"])
tools = [u for u in updates if u["sessionUpdate"] in ("tool_call", "tool_call_update")]
assert any(u["sessionUpdate"] == "tool_call" and u.get("status") == "in_progress"
           for u in tools), tools
assert any(u["sessionUpdate"] == "tool_call_update" and u.get("status") == "completed"
           for u in tools), tools
proc.stdin.close()
proc.wait(timeout=10)
print("chain progress ok")
PY
python3 "$tmp/chain_progress.py" "$prompt" "$tmp" "$base" || fail "chain progress"

echo "test_ai_native: ok"
