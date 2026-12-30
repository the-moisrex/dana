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
trap 'kill "${reply_server_pid:-}" 2>/dev/null || true; rm -rf "$tmp"' EXIT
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
import sqlite3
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
chunks = [u for u in updates if u["sessionUpdate"] == "component" and u.get("kind") == "cli"]
assert chunks and "".join(u["component"]["text"] for u in chunks) == "hello-cli\n", chunks
assert chunks[-1].get("append") is True, chunks[-1]
assert chunks[-1]["component"].get("plain") is True
assert chunks[-1]["component"].get("folded") is True

# A writer command stays expanded; a read-only command asks the client to fold.
message, updates = prompt(13, '.cli "cp --version"')
assert message["result"]["stopReason"] == "end_turn", message
chunks = [u for u in updates if u["sessionUpdate"] == "component" and u.get("kind") == "cli"]
assert chunks and "".join(u["component"]["text"] for u in chunks), chunks
assert chunks[-1]["component"].get("plain") is True, chunks
assert not chunks[-1]["component"].get("folded", False), chunks[-1]

message, updates = prompt(14, ".read long.txt")
assert message["result"]["stopReason"] == "end_turn", message
chunks = [u for u in updates if u["sessionUpdate"] == "component" and u.get("kind") == "output_box"]
assert chunks and "".join(u["component"]["text"] for u in chunks), chunks
assert chunks[-1]["component"].get("folded") is True, chunks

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
        if update["sessionUpdate"] == "component" and update.get("kind") == "cli":
            streamed.append(update["component"]["text"])
            if first_chunk_at is None and update["component"]["text"]:
                first_chunk_at = now
assert response_at is not None and first_chunk_at is not None
assert "".join(streamed) == "1\n2\n3\n4\n", streamed
assert response_at - first_chunk_at >= 0.5, f"output was buffered: {response_at - first_chunk_at:.2f}s"

# A modifier-only `.symbol` continues the symbols from an earlier submission, and
# the carried facts survive a session reload.
message, _ = prompt(9, ".symbol foo")
assert message["result"]["stopReason"] == "end_turn", message
send({"jsonrpc": "2.0", "id": 10, "method": "session/load",
      "params": {"sessionId": session_id, "cwd": cwd, "mcpServers": []}})
response_for(10)
message, updates = prompt(11, ".symbol +deps.all")
assert message["result"]["stopReason"] == "end_turn", message
outputs = [u["component"]["text"] for u in updates
           if u["sessionUpdate"] == "component" and u.get("kind") == "output_box"]
assert outputs and "Dependencies" in "".join(outputs), outputs

# A component-yielding tool sends a structured update alongside its text.
message, updates = prompt(16, ".list")
assert message["result"]["stopReason"] == "end_turn", message
components = [u for u in updates if u["sessionUpdate"] == "component" and u.get("kind") == "table"]
assert components and components[-1]["kind"] == "table", components
assert components[-1]["component"]["columns"][0]["header"] == "Prompt", components[-1]
assert components[-1]["component"]["rows"], components[-1]
assert not components[-1].get("actions"), components[-1]

message, _ = prompt(6, ".reply")
assert "error" in message, message
assert "no .ai.* or .chat.*" in message["error"]["message"], message

# A failed command is still recorded as a user message so command history can
# be seeded from the session store.
with sqlite3.connect(os.path.join(os.environ["PROMPT_STATE_DIR"], "dana.db")) as conn:
    rows = conn.execute("select data from message where session_id=? and role='user'",
                        (session_id,)).fetchall()
texts = [json.loads(row[0]).get("text") for row in rows]
assert ".reply" in texts, texts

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

# Revert and fork over ACP: revert truncates the live record and rebuilds the
# chain script, fork copies a prefix into a new stored session with provenance.
cat >"$tmp/revert_peer.py" <<'PY'
import json
import os
import sqlite3
import subprocess
import sys

prompt, cwd, state_dir = sys.argv[1], sys.argv[2], sys.argv[3]
proc = subprocess.Popen([prompt, "--acp-agent", "--chain"], cwd=cwd,
                        stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)


def send(message):
    proc.stdin.write(json.dumps(message) + "\n")
    proc.stdin.flush()


def recv():
    line = proc.stdout.readline()
    if not line:
        raise SystemExit("revert agent closed stdout")
    return json.loads(line)


def response_for(request_id):
    while True:
        message = recv()
        if message.get("id") == request_id:
            return message


def prompt(request_id, text):
    send({"jsonrpc": "2.0", "id": request_id, "method": "session/prompt",
          "params": {"sessionId": session_id,
                     "prompt": [{"type": "text", "text": text}]}})
    updates = []
    while True:
        message = recv()
        if message.get("id") == request_id:
            assert message["result"]["stopReason"] == "end_turn", message
            return updates
        if message.get("method") == "session/update":
            updates.append(message["params"]["update"])


def row(session):
    db = sqlite3.connect(os.path.join(state_dir, "dana.db"))
    found = db.execute("SELECT metadata, fork_session_id, fork_boundary FROM session WHERE id = ?",
                       (session,)).fetchone()
    db.close()
    return found


def message_count(session):
    db = sqlite3.connect(os.path.join(state_dir, "dana.db"))
    count = db.execute("SELECT count(*) FROM message WHERE session_id = ?", (session,)).fetchone()[0]
    db.close()
    return count


send({"jsonrpc": "2.0", "id": 1, "method": "initialize",
      "params": {"protocolVersion": 1, "clientCapabilities": {}}})
response_for(1)
send({"jsonrpc": "2.0", "id": 2, "method": "session/new", "params": {"cwd": cwd}})
session_id = response_for(2)["result"]["sessionId"]

prompt(3, "one")
prompt(4, "two")
prompt(5, "three")

# Fork before turn 3: keeps turns 1-2.
send({"jsonrpc": "2.0", "id": 6, "method": "session/fork",
      "params": {"sessionId": session_id, "boundary": 2}})
forked = response_for(6)
assert "result" in forked, forked
forked_id = forked["result"]["sessionId"]
assert forked_id != session_id, forked

source_row = row(session_id)
fork_row = row(forked_id)
assert fork_row is not None, "the fork was not stored"
fork_meta = json.loads(fork_row[0])
assert len(fork_meta["turns"]) == 2, fork_meta["turns"]
assert fork_row[1] == session_id, fork_row
assert fork_row[2] == json.loads(source_row[0])["turns"][2]["id"], fork_row

# Forking before turn 1 is rejected.
send({"jsonrpc": "2.0", "id": 7, "method": "session/fork",
      "params": {"sessionId": session_id, "boundary": 0}})
assert "error" in response_for(7), "fork at boundary 0 should fail"

# Revert to before turn 2: keeps only turn 1 and rebuilds the chain script.
send({"jsonrpc": "2.0", "id": 8, "method": "session/revert",
      "params": {"sessionId": session_id, "boundary": 1}})
reverted = response_for(8)
assert "result" in reverted, reverted
reverted_row = row(session_id)
reverted_meta = json.loads(reverted_row[0])
assert len(reverted_meta["turns"]) == 1, reverted_meta["turns"]
assert message_count(session_id) == 2, message_count(session_id)

updates = prompt(9, "replacement")
scripts = [u["content"]["text"] for u in updates if u["sessionUpdate"] == "chain_script"]
assert scripts and scripts[-1] == ".note one\n.note replacement\n", scripts

# Reverting past the head is rejected.
send({"jsonrpc": "2.0", "id": 10, "method": "session/revert",
      "params": {"sessionId": session_id, "boundary": 99}})
assert "error" in response_for(10), "revert past the head should fail"

# Reverting to boundary 0 clears the session and drops its stored row.
send({"jsonrpc": "2.0", "id": 11, "method": "session/revert",
      "params": {"sessionId": session_id, "boundary": 0}})
assert "result" in response_for(11), "revert to boundary 0 should succeed"
assert row(session_id) is None, "revert to boundary 0 should remove the stored row"

proc.stdin.close()
proc.wait(timeout=10)
print("revert/fork ok")
PY
python3 "$tmp/revert_peer.py" "$prompt" "$tmp" "$PROMPT_STATE_DIR" || fail "revert/fork failed"

# Direct `.ai.reply`/`.chat.reply` and `.reply` continue the previous provider
# across separate submissions, sending only the newly appended text. The
# provider speaks the OpenAI-compatible API to a local stub, so no network or
# external child tool is involved.
cat >"$tmp/reply_server.py" <<'PY'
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
            body = json.dumps({"data": [{"id": "stub-model"}]}).encode()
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
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.send_header("Cache-Control", "no-cache")
        self.send_header("Connection", "close")
        self.end_headers()
        for event in (
            {"choices": [{"delta": {"content": "answer-gap"}}]},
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
python3 "$tmp/reply_server.py" "$tmp/reply.port" "$tmp/reply.log" &
reply_server_pid=$!
for _ in $(seq 1 100); do
    [[ -s "$tmp/reply.port" ]] && break
    sleep 0.05
done
[[ -s "$tmp/reply.port" ]] || fail "the reply stub server did not start"
reply_base="http://127.0.0.1:$(cat "$tmp/reply.port")"

cat >"$tmp/reply_peer.py" <<'PY'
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

flags = f"--base-url {base} --api-key test -m stub-model --no-thinking"


def prompt(request_id, text):
    send({"jsonrpc": "2.0", "id": request_id, "method": "session/prompt",
          "params": {"sessionId": session_id,
                     "prompt": [{"type": "text", "text": text}]}})
    while True:
        message = recv()
        if message.get("id") == request_id:
            assert message["result"]["stopReason"] == "end_turn", message
            return


prompt(3, f".note first .ai.gap.plain {flags}")
prompt(4, f".note second .ai.reply {flags}")
prompt(5, f".note third .reply {flags}")
prompt(6, f".note fourth .chat.reply {flags}")
proc.stdin.close()
proc.wait(timeout=10)
print("reply chain ok")
PY
python3 "$tmp/reply_peer.py" "$prompt" "$tmp" "$reply_base" || fail "reply chain failed"
python3 - "$tmp/reply.log" <<'PY' || fail "reply chain did not continue the conversation"
import json
import sys

records = [json.loads(line) for line in open(sys.argv[1], encoding="utf-8") if line.strip()]
assert len(records) == 4, records


def last_user(body):
    for message in reversed(body.get("messages") or []):
        if isinstance(message, dict) and message.get("role") == "user":
            content = message.get("content")
            if isinstance(content, list):
                return "".join(str(part.get("text", "")) for part in content if isinstance(part, dict))
            return str(content)
    return ""


assert [last_user(record).strip() for record in records] == ["first", "second", "third", "fourth"], [
    last_user(record) for record in records
]
for index, record in enumerate(records):
    assert record.get("model") == "stub-model", record
    if index > 0:
        messages = record.get("messages") or []
        assert any(
            isinstance(message, dict)
            and message.get("role") == "assistant"
            and "answer-gap" in str(message.get("content") or "")
            for message in messages
        ), record
print("reply chain continuation ok")
PY

# ---- CLI `.reply` and TUI continuation of a terminal session ---------------
work="$tmp/terminal-work"
mkdir -p "$work"
term_env=(PROMPT_TERMINAL_SID=5555 PROMPT_TERMINAL_TTY=/dev/pts/55)
flags="--base-url $reply_base --api-key test -m stub-model --no-thinking"

set +e
out=$(cd "$work" && env "${term_env[@]}" "$prompt" .reply 2>&1)
status=$?
set -e
[ "$status" -ne 0 ] || fail ".reply in a fresh terminal succeeded"
echo "$out" | grep -Fq 'no .ai.* or .chat.*' || fail ".reply in a fresh terminal: $out"

out=$(cd "$work" && env "${term_env[@]}" "$prompt" .note first .ai.gap.plain $flags 2>/dev/null)
[[ $out == *'answer-gap'* ]] || fail "CLI chat did not answer: $out"
out=$(cd "$work" && printf 'follow up\n' | env "${term_env[@]}" "$prompt" .reply $flags 2>/dev/null)
[[ $out == *'answer-gap'* ]] || fail "CLI .reply with piped text did not answer: $out"
out=$(cd "$work" && env "${term_env[@]}" "$prompt" .note "second follow" .reply $flags 2>/dev/null)
[[ $out == *'answer-gap'* ]] || fail "CLI .note + .reply did not answer: $out"
out=$(cd "$work" && env "${term_env[@]}" "$prompt" .note fresh .ai.gap.plain $flags .note "after new" .reply $flags 2>/dev/null)
[[ $out == *'answer-gap'* ]] || fail "CLI in-chain .reply did not answer: $out"

# A fresh TUI session in the same terminal/cwd continues the CLI chain state.
out=$(cd "$work" && env "${term_env[@]}" "$prompt" .note tui-first .ai.gap.plain $flags 2>/dev/null)
[[ $out == *'answer-gap'* ]] || fail "CLI chat before TUI did not answer: $out"

cat >"$tmp/tui_continue_peer.py" <<'PY'
import json
import os
import subprocess
import sys

prompt, cwd, flags = sys.argv[1], sys.argv[2], sys.argv[3]
proc = subprocess.Popen([prompt, "--acp-agent", "--chain"], cwd=cwd,
                        stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)


def send(message):
    proc.stdin.write(json.dumps(message) + "\n")
    proc.stdin.flush()


def recv():
    line = proc.stdout.readline()
    if not line:
        raise SystemExit("tui continue agent closed stdout")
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
      "params": {"cwd": cwd, "continue_terminal": True}})
session_id = response_for(2)["result"]["sessionId"]
send({"jsonrpc": "2.0", "id": 3, "method": "session/prompt",
      "params": {"sessionId": session_id,
                 "prompt": [{"type": "text", "text": ".note from-tui .reply " + flags}]}})
message = response_for(3)
assert message["result"]["stopReason"] == "end_turn", message
proc.stdin.close()
proc.wait(timeout=10)
print("tui continuation ok")
PY
(cd "$work" && env "${term_env[@]}" python3 "$tmp/tui_continue_peer.py" "$prompt" "$work" "$flags") || fail "TUI continuation failed"

kill "$reply_server_pid" 2>/dev/null || true
wait "$reply_server_pid" 2>/dev/null || true
python3 - "$tmp/reply.log" <<'PY' || fail "CLI/TUI reply continuation is wrong"
import json
import sys

records = [json.loads(line) for line in open(sys.argv[1], encoding="utf-8") if line.strip()]
assert len(records) == 11, len(records)


def last_user(body):
    for message in reversed(body.get("messages") or []):
        if isinstance(message, dict) and message.get("role") == "user":
            content = message.get("content")
            if isinstance(content, list):
                return "".join(str(part.get("text", "")) for part in content if isinstance(part, dict))
            return str(content)
    return ""


assert [last_user(record).strip() for record in records[4:]] == [
    "first", "follow up", "second follow", "fresh", "after new", "tui-first", "from-tui"
], [last_user(record) for record in records[4:]]
for index in (5, 6, 8, 10):
    messages = records[index].get("messages") or []
    assert any(
        isinstance(message, dict)
        and message.get("role") == "assistant"
        and "answer-gap" in str(message.get("content") or "")
        for message in messages
    ), records[index]
print("CLI/TUI reply continuation ok")
PY

# Outside a session scope, `.reply` explains what is missing instead of
# guessing from process-wide environment state.
set +e
out=$(printf 'ctx\n' | "$prompt" .reply 2>&1)
status=$?
set -e
[ "$status" -ne 0 ] || fail ".reply outside a session succeeded"
echo "$out" | grep -Fq 'no .ai.* or .chat.*' || fail ".reply outside a session: $out"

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
