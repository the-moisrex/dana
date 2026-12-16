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
        replayed.append(message["params"]["update"]["content"]["text"])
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
cat >"$tmp/chain_peer.py" <<'PY'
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
outputs = [u["content"]["text"] for u in updates if u["sessionUpdate"] == "chain_output"]
assert outputs and outputs[-1] == "hello-cli\n", outputs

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
assert outputs and "Dependencies" in outputs[-1], outputs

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

proc.stdin.close()
proc.wait(timeout=10)
print("chain mode ok")
PY

python3 "$tmp/chain_peer.py" "$prompt" "$tmp" || fail "chain mode failed"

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

echo "test_acp: all checks passed"
