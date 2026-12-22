#!/usr/bin/env bash
# End-to-end ACP (Phase 8B): the stdio agent round trip (initialize, session/new,
# session/prompt, session/update, session/load) and the client running a prompt
# against a fake agent whose permission request is answered by local policy.
set -euo pipefail

prompt=$1

# The dispatcher reads stdin whenever it is not a terminal. These tests never
# feed the script's own stdin, so detach it.
exec </dev/null

tmp=$(mktemp -d "${TMPDIR:-/tmp}/prompt-acp.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
export PROMPT_STATE_DIR="$tmp/state"
export XDG_CONFIG_HOME="$tmp/config"

fail() {
    echo "test_acp: $*" >&2
    exit 1
}

# ---- the agent side ---------------------------------------------------------
cat >"$tmp/agent_peer.py" <<'PY'
import json
import subprocess
import sys

prompt, cwd = sys.argv[1], sys.argv[2]
proc = subprocess.Popen([prompt, "--acp-agent", "--echo"], stdin=subprocess.PIPE,
                        stdout=subprocess.PIPE, text=True)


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
result = response_for(1)["result"]
assert result["protocolVersion"] == 1, result
assert result["agentCapabilities"]["loadSession"] is True, result
# The client discovers the selectable agents from `initialize`.
advertised = {agent["name"] for agent in result["agents"]}
assert {"build", "plain", "plan"} <= advertised, result["agents"]
# Presentation is the client's concern, so the wire format carries no style.
assert all("color" not in agent for agent in result["agents"]), result["agents"]

send({"jsonrpc": "2.0", "id": 2, "method": "session/new",
      "params": {"cwd": cwd, "mcpServers": []}})
session_id = response_for(2)["result"]["sessionId"]
assert session_id.startswith("sess_"), session_id

send({"jsonrpc": "2.0", "id": 3, "method": "session/prompt",
      "params": {"sessionId": session_id,
                 "prompt": [{"type": "text", "text": "hello acp"}]}})
updates = []
while True:
    message = recv()
    if message.get("id") == 3:
        assert message["result"]["stopReason"] == "end_turn", message
        break
    if message.get("method") == "session/update":
        updates.append(message["params"]["update"])
chunks = [u["content"]["text"] for u in updates if u["sessionUpdate"] == "agent_message_chunk"]
assert chunks == ["hello acp"], chunks

# A second turn on the same session.
send({"jsonrpc": "2.0", "id": 4, "method": "session/prompt",
      "params": {"sessionId": session_id,
                 "prompt": [{"type": "text", "text": "again"}]}})
while True:
    message = recv()
    if message.get("id") == 4:
        assert message["result"]["stopReason"] == "end_turn", message
        break

# Resume after a restart: load replays the stored history.
send({"jsonrpc": "2.0", "id": 5, "method": "session/load",
      "params": {"sessionId": session_id, "cwd": cwd, "mcpServers": []}})
replayed = []
while True:
    message = recv()
    if message.get("id") == 5:
        assert "result" in message, message
        break
    if message.get("method") == "session/update":
        update = message["params"]["update"]
        if "content" in update:
            replayed.append(update["content"]["text"])
assert "hello acp" in replayed, replayed

# Switching the agent on a live session is accepted and persisted.
send({"jsonrpc": "2.0", "id": 6, "method": "session/set_agent",
      "params": {"sessionId": session_id, "agent": "plan"}})
assert response_for(6)["result"] == {}, "session/set_agent failed"

proc.stdin.close()
proc.wait(timeout=10)
print("agent round trip ok")
PY

python3 "$tmp/agent_peer.py" "$prompt" "$tmp" || fail "agent round trip failed"

# ---- chain mode -------------------------------------------------------------
# Without a provider the agent builds a prompt script: a plain message becomes a
# note that only grows the context, `.reply` needs an earlier `.ai.*`/`.chat.*`,
# and the TUI is told the script and the newly added context.
printf 'struct dep { int x; };\nstruct foo { dep d; };\n' >"$tmp/sym.cpp"
seq 1 20 >"$tmp/long.txt"
cat >"$tmp/chain_peer.py" <<'PY'
import json
import os
import subprocess
import sys
import time

prompt, cwd = sys.argv[1], sys.argv[2]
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

send({"jsonrpc": "2.0", "id": 2, "method": "session/new",
      "params": {"cwd": cwd}})
session_id = response_for(2)["result"]["sessionId"]


def prompt(request_id, text):
    send({"jsonrpc": "2.0", "id": request_id, "method": "session/prompt",
          "params": {"sessionId": session_id,
                     "prompt": [{"type": "text", "text": text}]}})
    updates = []
    while True:
        message = recv()
        if message.get("id") == request_id:
            return message, updates
        if message.get("method") == "session/update":
            updates.append(message["params"]["update"])


message, updates = prompt(3, "hello context")
assert message["result"]["stopReason"] == "end_turn", message
scripts = [u["content"]["text"] for u in updates if u["sessionUpdate"] == "chain_script"]
contexts = [u["content"]["text"] for u in updates if u["sessionUpdate"] == "chain_context"]
assert scripts and scripts[-1] == '.note "hello context"\n', scripts
assert contexts and contexts[-1] == "hello context\n", contexts

message, updates = prompt(4, ".note second")
assert message["result"]["stopReason"] == "end_turn", message
scripts = [u["content"]["text"] for u in updates if u["sessionUpdate"] == "chain_script"]
contexts = [u["content"]["text"] for u in updates if u["sessionUpdate"] == "chain_context"]
assert scripts and scripts[-1] == '.note "hello context"\n.note second\n', scripts
assert contexts and contexts[-1] == "second\n", contexts

message, updates = prompt(5, '.cli "printf hello-cli"')
chunks = [u for u in updates if u["sessionUpdate"] == "chain_output"]
assert chunks and "".join(u["content"]["text"] for u in chunks) == "hello-cli\n", chunks
assert chunks[-1].get("plain") is True
assert chunks[-1].get("folded") is True

# A writer command stays expanded; a read-only command asks the client to fold.
message, updates = prompt(13, '.cli "cp --version"')
assert message["result"]["stopReason"] == "end_turn", message
chunks = [u for u in updates if u["sessionUpdate"] == "chain_output"]
assert chunks and "".join(u["content"]["text"] for u in chunks), chunks
assert chunks[-1].get("plain") is True, chunks
assert not chunks[-1].get("folded", False), chunks[-1]

message, updates = prompt(14, ".read long.txt")
assert message["result"]["stopReason"] == "end_turn", message
chunks = [u for u in updates if u["sessionUpdate"] == "chain_output"]
assert chunks and "".join(u["content"]["text"] for u in chunks), chunks
assert chunks[-1].get("folded") is True, chunks

# Output streams as it is produced: the first chunk must arrive well before the
# command exits, not in one buffered update at the end.
send({"jsonrpc": "2.0", "id": 15, "method": "session/prompt",
      "params": {"sessionId": session_id,
                 "prompt": [{"type": "text", "text": ".cli seq 1 2; sleep 1; seq 3 4"}]}})
first_chunk_at = None
response_at = None
streamed = []
while True:
    message = recv()
    now = time.monotonic()
    if message.get("id") == 15:
        response_at = now
        break
    if message.get("method") == "session/update":
        update = message["params"]["update"]
        if update["sessionUpdate"] == "chain_output":
            streamed.append(update["content"]["text"])
            if first_chunk_at is None and update["content"]["text"]:
                first_chunk_at = now
assert response_at is not None and first_chunk_at is not None
assert "".join(streamed) == "1\n2\n3\n4\n", streamed
assert response_at - first_chunk_at >= 0.5, f"output was buffered: {response_at - first_chunk_at:.2f}s"

# A modifier-only `.spp` continues the symbols from an earlier submission, and
# the carried facts survive a session reload.
message, _ = prompt(9, ".spp foo")
assert message["result"]["stopReason"] == "end_turn", message
send({"jsonrpc": "2.0", "id": 10, "method": "session/load",
      "params": {"sessionId": session_id, "cwd": cwd, "mcpServers": []}})
response_for(10)
message, updates = prompt(11, ".spp +deps.all")
assert message["result"]["stopReason"] == "end_turn", message
outputs = [u["content"]["text"] for u in updates if u["sessionUpdate"] == "chain_output"]
assert outputs and "Dependencies" in "".join(outputs), outputs

message, _ = prompt(6, ".reply")
assert "error" in message, message
assert "no .ai.* or .chat.*" in message["error"]["message"], message

# session/reset drops the built script and context, so a cleared client does not
# get its old history replayed on the next submission.
send({"jsonrpc": "2.0", "id": 7, "method": "session/reset",
      "params": {"sessionId": session_id}})
while True:
    message = recv()
    if message.get("id") == 7:
        assert "result" in message, message
        break

message, updates = prompt(8, "fresh")
scripts = [u["content"]["text"] for u in updates if u["sessionUpdate"] == "chain_script"]
assert scripts and scripts[-1] == '.note fresh\n', scripts

# An invalid step is treated as a note, and its leading dot is quoted so the
# script does not read like a real chain step.
message, updates = prompt(12, ".fdsafdsaf")
scripts = [u["content"]["text"] for u in updates if u["sessionUpdate"] == "chain_script"]
assert scripts and scripts[-1] == '.note fresh\n.note ".fdsafdsaf"\n', scripts

# Cancelling a running chain child must interrupt it promptly instead of
# waiting for the command to finish.
send({"jsonrpc": "2.0", "id": 20, "method": "session/prompt",
      "params": {"sessionId": session_id,
                 "prompt": [{"type": "text", "text": '.cli "sleep 30"'}]}})
time.sleep(0.4)
started = time.monotonic()
send({"jsonrpc": "2.0", "method": "session/cancel", "params": {"sessionId": session_id}})
while True:
    message = recv()
    if message.get("id") == 20:
        break
elapsed = time.monotonic() - started
assert message["result"]["stopReason"] == "cancelled", message
assert elapsed < 5.0, f"cancel took {elapsed:.2f}s"

proc.stdin.close()
proc.wait(timeout=10)
print("chain mode ok")
PY

python3 "$tmp/chain_peer.py" "$prompt" "$tmp" || fail "chain mode failed"

# Direct `.ai.reply`/`.chat.reply` and `.reply` continue the previous provider
# across separate submissions, sending only the newly appended text.
mkdir -p "$tmp/provider"
cp "$prompt" "$tmp/provider/prompt"
cat >"$tmp/provider/ai.gap" <<'PY'
#!/usr/bin/env python3
import json
import os
import sys

args = sys.argv[1:]
context_file = None
for arg in args:
    if arg.startswith("--context-file="):
        context_file = arg.split("=", 1)[1]
text = sys.stdin.read()
with open(os.environ["REPLY_LOG"], "a", encoding="utf-8") as handle:
    handle.write(json.dumps({"args": args, "stdin": text}) + "\n")
plain = "answer-gap"
if context_file:
    open(context_file, "w", encoding="utf-8").write(plain)
print(plain)
PY
chmod +x "$tmp/provider/ai.gap"
cat >"$tmp/reply_peer.py" <<'PY'
import json
import os
import subprocess
import sys

prompt, cwd = sys.argv[1], sys.argv[2]
proc = subprocess.Popen([prompt, "--acp-agent", "--chain"], cwd=cwd,
                        stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)


def send(message):
    proc.stdin.write(json.dumps(message) + "\n")
    proc.stdin.flush()


def recv():
    line = proc.stdout.readline()
    if not line:
        raise SystemExit("reply agent closed stdout")
    return json.loads(line)


def response_for(request_id):
    while True:
        message = recv()
        if message.get("id") == request_id:
            return message


send({"jsonrpc": "2.0", "id": 1, "method": "initialize",
      "params": {"protocolVersion": 1, "clientCapabilities": {}}})
response_for(1)
send({"jsonrpc": "2.0", "id": 2, "method": "session/new",
      "params": {"cwd": cwd}})
session_id = response_for(2)["result"]["sessionId"]


def prompt(request_id, text):
    send({"jsonrpc": "2.0", "id": request_id, "method": "session/prompt",
          "params": {"sessionId": session_id,
                     "prompt": [{"type": "text", "text": text}]}})
    while True:
        message = recv()
        if message.get("id") == request_id:
            assert message["result"]["stopReason"] == "end_turn", message
            return


prompt(3, ".note first .chat.gap")
prompt(4, ".note second .ai.reply")
prompt(5, ".note third .reply")
prompt(6, ".note fourth .chat.reply")
proc.stdin.close()
proc.wait(timeout=10)

records = [json.loads(line) for line in open(os.environ["REPLY_LOG"], encoding="utf-8")]
assert len(records) == 4, records
assert [record["stdin"].strip() for record in records] == ["first", "second", "third", "fourth"], records
assert "-c" not in records[0]["args"] and "--reply" not in records[0]["args"], records[0]
for record in records[1:]:
    assert "-c" in record["args"] and "--reply" in record["args"], record
print("reply chain ok")
PY
REPLY_LOG="$tmp/reply.log" PROMPT_AI_TOOL=1 python3 "$tmp/reply_peer.py" "$tmp/provider/prompt" "$tmp" || fail "reply chain failed"

# `.reply` forwards the accumulated context to the actor named by
# DANA_REPLY_ACTOR (the agent exports the last `.ai.*`/`.chat.*` this way).
out=$(printf 'int main() { return 0; }\n' | DANA_REPLY_ACTOR=cpp.core "$prompt" .reply --brief 2>&1)
echo "$out" | grep -q "C++ Core Guidelines" || fail ".reply did not forward the context to its actor"

# The agent exports the last actor (e.g. `chat.gap`); `.reply` maps it to the
# reply variant (`.chat.reply`/`.ai.reply`) so it continues the existing
# conversation instead of starting a new one. With no saved terminal chat the
# reply variant must say so.
out=$(printf 'ctx\n' | DANA_REPLY_ACTOR=chat.gap "$prompt" .reply 2>&1) &&
    fail ".reply should have failed without a saved chat"
echo "$out" | grep -q "no AI chat found" || fail ".reply did not use the reply variant"

# ---- the client side --------------------------------------------------------
cat >"$tmp/fake_agent.py" <<'PY'
import json
import sys


def send(message):
    sys.stdout.write(json.dumps(message) + "\n")
    sys.stdout.flush()


def recv():
    line = sys.stdin.readline()
    if not line:
        raise SystemExit(0)
    return json.loads(line)


while True:
    message = recv()
    method = message.get("method")
    if method == "initialize":
        send({"jsonrpc": "2.0", "id": message["id"], "result": {
            "protocolVersion": 1,
            "agentCapabilities": {"loadSession": True,
                                  "promptCapabilities": {"image": False, "audio": False,
                                                         "embeddedContext": True}},
            "agentInfo": {"name": "fake", "version": "1"}}})
    elif method == "session/new":
        send({"jsonrpc": "2.0", "id": message["id"], "result": {"sessionId": "sess_fake"}})
    elif method == "session/load":
        send({"jsonrpc": "2.0", "id": message["id"], "result": {}})
    elif method == "session/prompt":
        session_id = message["params"]["sessionId"]
        send({"jsonrpc": "2.0", "method": "session/update", "params": {
            "sessionId": session_id,
            "update": {"sessionUpdate": "agent_message_chunk",
                       "content": {"type": "text", "text": "hello from fake"}}}})
        send({"jsonrpc": "2.0", "id": 100, "method": "session/request_permission", "params": {
            "sessionId": session_id,
            "toolCall": {"toolCallId": "t1", "title": "run", "name": "cli", "kind": "execute",
                         "rawInput": {"command": ["sudo", "rm", "-rf", "/"]}},
            "options": [{"optionId": "allow-once", "name": "Allow", "kind": "allow_once"},
                        {"optionId": "reject-once", "name": "Reject", "kind": "reject_once"}]}})
        answer = recv()
        option = answer["result"]["outcome"]["optionId"]
        send({"jsonrpc": "2.0", "method": "session/update", "params": {
            "sessionId": session_id,
            "update": {"sessionUpdate": "agent_message_chunk",
                       "content": {"type": "text", "text": "perm=" + option}}}})
        send({"jsonrpc": "2.0", "id": message["id"], "result": {"stopReason": "end_turn"}})
    elif "id" in message:
        send({"jsonrpc": "2.0", "id": message["id"], "result": {}})
PY

mkdir -p "$tmp/config/prompt"
cat >"$tmp/config/prompt/acp.json" <<JSON
{"agents": {"fake": {"command": ["python3", "$tmp/fake_agent.py"], "cwd": "$tmp"}}}
JSON

out=$(cd "$tmp" && "$prompt" acp run fake "hi")
echo "$out" | grep -q "hello from fake" || fail "client did not stream the agent message"
echo "$out" | grep -q "perm=reject-once" || fail "local policy did not reject the remote permission request"

# Loading an existing session goes through session/load before the prompt.
out=$(cd "$tmp" && "$prompt" acp run fake --session sess_fake "again")
echo "$out" | grep -q "hello from fake" || fail "client did not resume the session"

# `acp list` reads the same config without connecting.
list=$(cd "$tmp" && "$prompt" acp list)
echo "$list" | grep -q "fake" || fail "acp list did not show the configured agent"

# ---- provider mode: timeline persistence and streaming cancellation ---------
cat >"$tmp/provider_peer.py" <<'PYPROVIDER'
import json
import os
import sqlite3
import subprocess
import sys
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

prompt, cwd, state_dir = sys.argv[1], sys.argv[2], sys.argv[3]
slow_started = threading.Event()

class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *args):
        pass

    def _body(self):
        length = int(self.headers.get("Content-Length") or 0)
        return self.rfile.read(length) if length else b""

    def do_POST(self):
        body = self._body()
        try:
            request = json.loads(body.decode("utf-8", "replace") or "{}")
        except Exception:
            request = {}
        messages = request.get("messages") or []
        last_user = ""
        for message in reversed(messages):
            if isinstance(message, dict) and message.get("role") == "user":
                last_user = str(message.get("content") or "")
                break
        has_tools = bool(request.get("tools"))
        has_tool_result = any(isinstance(m, dict) and m.get("role") == "tool" for m in messages)
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.send_header("Cache-Control", "no-cache")
        self.send_header("Connection", "close")
        self.end_headers()
        if "SLOW" in last_user:
            slow_started.set()
            try:
                self.wfile.write(b'data: {"choices":[{"delta":{"content":"partial "}}]}\n\n')
                self.wfile.flush()
                time.sleep(30)
            except Exception:
                pass
            return
        if has_tools and not has_tool_result:
            events = [
                {"choices": [{"delta": {"tool_calls": [
                    {"index": 0, "id": "call_1", "type": "function",
                     "function": {"name": "glob", "arguments": "{\"pattern\":\"*.txt\"}"}}]}}]},
                {"choices": [{"delta": {}, "finish_reason": "tool_calls"}]},
            ]
        elif has_tools and has_tool_result:
            events = [
                {"choices": [{"delta": {"content": "tool loop done"}}]},
                {"choices": [{"delta": {}, "finish_reason": "stop"}]},
            ]
        else:
            events = [
                {"choices": [{"delta": {"content": "plain answer"}}]},
                {"choices": [{"delta": {}, "finish_reason": "stop"}]},
            ]
        try:
            for event in events:
                self.wfile.write(("data: " + json.dumps(event) + "\n\n").encode())
                self.wfile.flush()
            self.wfile.write(b"data: [DONE]\n\n")
            self.wfile.flush()
        except Exception:
            pass

server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
server.daemon_threads = True
threading.Thread(target=server.serve_forever, daemon=True).start()
base = f"http://127.0.0.1:{server.server_address[1]}"

proc = subprocess.Popen(
    [prompt, "--acp-agent", "--provider", "openai", "--yes",
     "--base-url", base, "--api-key", "test", "-m", "stub-model"],
    cwd=cwd, stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)

def send(message):
    proc.stdin.write(json.dumps(message) + "\n")
    proc.stdin.flush()

def recv():
    line = proc.stdout.readline()
    if not line:
        raise SystemExit("provider agent closed stdout")
    return json.loads(line)

def response_for(request_id):
    while True:
        message = recv()
        if message.get("id") == request_id:
            return message

send({"jsonrpc": "2.0", "id": 1, "method": "initialize",
      "params": {"protocolVersion": 1, "clientCapabilities": {}}})
response_for(1)
send({"jsonrpc": "2.0", "id": 2, "method": "session/new",
      "params": {"cwd": cwd}})
session_id = response_for(2)["result"]["sessionId"]

send({"jsonrpc": "2.0", "id": 3, "method": "session/prompt",
      "params": {"sessionId": session_id,
                 "prompt": [{"type": "text", "text": "use a tool"}]}})
updates = []
while True:
    message = recv()
    if message.get("id") == 3:
        assert message["result"]["stopReason"] == "end_turn", message
        break
    if message.get("method") == "session/update":
        updates.append(message["params"]["update"])
tool_calls = [u for u in updates if u.get("sessionUpdate") == "tool_call"]
assert any(u.get("name") == "glob" for u in tool_calls), updates
assert any(u.get("sessionUpdate") == "tool_call_update" and u.get("status") == "completed" for u in updates), updates

# The durable timeline must contain the tool call and its result, not just the
# user/assistant prose, so reopening the TUI restores the work.
db = sqlite3.connect(os.path.join(state_dir, "dana.db"))
row = db.execute("SELECT metadata FROM session WHERE id = ?", (session_id,)).fetchone()
assert row is not None, "session row missing"
timeline = json.loads(row[0]).get("timeline") or []
tools = [entry for entry in timeline if entry.get("kind") == "tool"]
assert tools and tools[0].get("name") == "glob", timeline
assert tools[0].get("status") == "completed", tools
assert "a.txt" in (tools[0].get("detail") or ""), tools
assert any(entry.get("kind") == "assistant" and "tool loop done" in entry.get("text", "") for entry in timeline), timeline
db.close()

# Cancelling while the provider is streaming must abort the HTTP transfer and
# return promptly instead of waiting for the model to finish.
send({"jsonrpc": "2.0", "id": 4, "method": "session/prompt",
      "params": {"sessionId": session_id,
                 "prompt": [{"type": "text", "text": "SLOW"}]}})
assert slow_started.wait(5), "the model request did not start"
started = time.monotonic()
send({"jsonrpc": "2.0", "method": "session/cancel", "params": {"sessionId": session_id}})
while True:
    message = recv()
    if message.get("id") == 4:
        break
elapsed = time.monotonic() - started
assert message["result"]["stopReason"] == "cancelled", message
assert elapsed < 5.0, f"provider cancel took {elapsed:.2f}s"

proc.stdin.close()
proc.wait(timeout=10)
print("provider timeline and cancel ok")
PYPROVIDER

printf 'a.txt\n' >"$tmp/a.txt"
python3 "$tmp/provider_peer.py" "$prompt" "$tmp" "$PROMPT_STATE_DIR" || fail "provider timeline/cancel failed"

echo "test_acp: all checks passed"
