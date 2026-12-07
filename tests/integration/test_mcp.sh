#!/usr/bin/env bash
# MCP server and client (Phase 8A): the prompt binary speaks MCP over stdio, and
# the client discovers its tools, advertises them in the catalog, and dispatches
# a call through the same executor and policy.
set -euo pipefail

prompt=$1

# The dispatcher reads stdin whenever it is not a terminal. These tests
# never feed the script's own stdin, so detach it: a caller with an open
# pipe (a harness, `... | bash`) would otherwise block every invocation.
exec </dev/null

tmp=$(mktemp -d "${TMPDIR:-/tmp}/prompt-mcp.XXXXXX")
trap 'rm -rf "$tmp"' EXIT

export XDG_CONFIG_HOME="$tmp/config"
mkdir -p "$XDG_CONFIG_HOME/prompt"

fail() {
    echo "test_mcp: $*" >&2
    exit 1
}

printf 'hello\nworld\n' >"$tmp/hello.txt"

# The peer is the prompt binary itself, in server mode.
cat >"$XDG_CONFIG_HOME/prompt/mcp.json" <<EOF
{"servers": {"local": {"command": ["$prompt", "--mcp-server", "--yes"]}}}
EOF

# 1. Raw server round trip: initialize, then call `read`.
{
    printf '%s\n' '{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-03-26"}}'
    printf '%s\n' "{\"jsonrpc\":\"2.0\",\"id\":2,\"method\":\"tools/call\",\"params\":{\"name\":\"read\",\"arguments\":{\"file\":\"$tmp/hello.txt\"}}}"
} | "$prompt" --mcp-server --yes >"$tmp/server.out"

grep -q '"protocolVersion":"2025-03-26"' "$tmp/server.out" || fail "initialize did not echo the protocol version"
grep -q 'hello' "$tmp/server.out" || fail "tools/call did not return the file content"

# 2. Client discovery and catalog integration. The dispatcher reads stdin when
# it is not a terminal, so every client invocation gets /dev/null; otherwise a
# caller with an open pipe (a test harness, `... | bash`) blocks it forever.
"$prompt" mcp connect </dev/null >"$tmp/connect.out"
grep -q '^local$' "$tmp/connect.out" || fail "the server was not connected"
grep -q 'tool(s) registered' "$tmp/connect.out" || fail "no tools were registered"

"$prompt" .mcp connect .tools --for native </dev/null >"$tmp/tools.out"
grep -q '"name":"local__read"' "$tmp/tools.out" || fail "a discovered tool is missing from the native catalog"

# 3. A remote call goes through the executor.
"$prompt" mcp call local__read "{\"file\":\"$tmp/hello.txt\"}" --yes </dev/null >"$tmp/call.out"
grep -q 'hello' "$tmp/call.out" || fail "the remote call did not return the file content"

# 4. Policy applies to the namespaced remote tool.
printf 'deny local__read\n' >"$XDG_CONFIG_HOME/prompt/policy"
if "$prompt" mcp call local__read "{\"file\":\"$tmp/hello.txt\"}" --yes </dev/null >"$tmp/denied.out" 2>&1; then
    fail "a denied remote tool still ran"
fi
grep -q 'denied by policy' "$tmp/denied.out" || fail "the denial was not reported"

echo "test_mcp: ok"
