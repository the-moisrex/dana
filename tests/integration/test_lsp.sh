#!/usr/bin/env bash
set -euo pipefail

PROMPT="$1"

# The dispatcher reads stdin whenever it is not a terminal. These tests
# never feed the script's own stdin, so detach it: a caller with an open
# pipe (a harness, `... | bash`) would otherwise block every invocation.
exec </dev/null

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
FIXTURE="$ROOT/fixtures/fake_lsp_server.py"

tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT

export XDG_RUNTIME_DIR="$tmp/runtime"
mkdir -p "$XDG_RUNTIME_DIR"
export FAKE_LSP_START_LOG="$tmp/starts.log"

cat > "$tmp/main.cpp" <<'EOF'
int main() {
  return 0;
}
EOF

cat > "$tmp/.lsp.json" <<EOF
{"servers":{"cpp":{"command":["python3","$FIXTURE"],"extensions":["cpp"],"root_markers":["main.cpp"],"language_id":"cpp"}}}
EOF

cd "$tmp"

fail() {
    echo "FAIL: $1" >&2
    exit 1
}

# One-shot document symbols.
out="$("$PROMPT" lsp.symbols --file main.cpp --no-broker --json)"
echo "$out" | grep -q '"name": "main"' || fail "documentSymbols returned main"
echo "$out" | grep -q '"name": "helper"' || fail "documentSymbols returned the nested helper"

# Workspace symbols.
out="$("$PROMPT" lsp.symbols main --lang cpp --no-broker)"
echo "$out" | grep -q 'main' || fail "workspace/symbol returned a symbol"

# Definition.
out="$("$PROMPT" lsp.definition main.cpp:1:1 --no-broker)"
echo "$out" | grep -q 'main.cpp:4:6' || fail "definition location: $out"

# References.
out="$("$PROMPT" lsp.references main.cpp:1:1 --no-broker)"
[ "$(printf '%s\n' "$out" | wc -l)" -eq 2 ] || fail "two references: $out"

# Hover.
out="$("$PROMPT" lsp.hover main.cpp:1:1 --no-broker)"
echo "$out" | grep -q 'int main()' || fail "hover text: $out"

# Diagnostics.
out="$("$PROMPT" lsp.diagnostics main.cpp --no-broker)"
echo "$out" | grep -q 'a fake warning' || fail "diagnostics: $out"

# Rename --dry-run leaves the file alone.
before="$(cat main.cpp)"
out="$("$PROMPT" lsp.rename main.cpp:1:1 renamed --no-broker --dry-run)"
echo "$out" | grep -q 'renamed' || fail "rename diff: $out"
[ "$(cat main.cpp)" = "$before" ] || fail "rename --dry-run modified the file"

# Raw --line/--col are 0-based LSP positions.
out="$("$PROMPT" lsp.hover main.cpp --line 0 --col 0 --no-broker)"
echo "$out" | grep -q 'int main()' || fail "hover with --line/--col: $out"

# A raw request shares the opened document with the request in one-shot mode.
uri="file://$tmp/main.cpp"
out="$("$PROMPT" lsp.request textDocument/hover --file main.cpp --no-broker \
    --params "{\"textDocument\":{\"uri\":\"$uri\"},\"position\":{\"line\":0,\"character\":0}}")"
echo "$out" | grep -q 'int main()' || fail "raw request: $out"

# The lsp.* prompts compose with `.read` just like `.clang-tidy`.
out="$("$PROMPT" .read main.cpp .lsp.diagnostics)"
echo "$out" | grep -q 'a fake warning' || fail "chain diagnostics: $out"
out="$("$PROMPT" .read main.cpp .lsp.symbols)"
echo "$out" | grep -q 'function main' || fail "chain symbols: $out"
out="$("$PROMPT" .read main.cpp .lsp.hover --line 0 --col 0)"
echo "$out" | grep -q 'int main()' || fail "chain hover: $out"
out="$("$PROMPT" .read main.cpp .lsp.request textDocument/hover \
    --params "{\"textDocument\":{\"uri\":\"$uri\"},\"position\":{\"line\":0,\"character\":0}}")"
echo "$out" | grep -q 'int main()' || fail "chain request: $out"

# An explicit FILE still wins over the chain's files.
out="$("$PROMPT" .read main.cpp .lsp.symbols --file main.cpp --workspace)"
echo "$out" | grep -q 'main' || fail "explicit --workspace: $out"

# Chain exclusions apply to the fallback file list.
if out="$("$PROMPT" .files.exclude main.cpp .read main.cpp .lsp.diagnostics 2>&1)"; then
    fail "excluded chain file should leave no diagnostics target: $out"
fi

# Rename applies the edits by default.
"$PROMPT" lsp.rename main.cpp:1:1 renamed --no-broker >/dev/null
grep -q 'renamed' main.cpp || fail "rename did not apply the edit"

# Broker reuse: two invocations, one language-server start.
"$PROMPT" lsp.servers --stop-all >/dev/null 2>&1 || true
rm -f "$FAKE_LSP_START_LOG"
"$PROMPT" lsp.symbols --file main.cpp --json >/dev/null
"$PROMPT" lsp.symbols --file main.cpp --json >/dev/null
starts="$(wc -l < "$FAKE_LSP_START_LOG")"
[ "$starts" -eq 1 ] || fail "expected one broker-owned server start, saw $starts"

# Multiple steps reuse the broker but use one connection per request.
cp main.cpp other.cpp
out="$("$PROMPT" lsp.diagnostics main.cpp other.cpp)"
[ "$(printf '%s\n' "$out" | grep -c 'a fake warning')" -eq 2 ] || fail "multi-file broker diagnostics: $out"

# A later invocation from another directory still resolves the relative path
# against its own cwd, not the broker's.
mkdir -p sub
out="$(cd sub && "$PROMPT" lsp.hover ../main.cpp:1:1)"
echo "$out" | grep -q 'int main()' || fail "broker resolves relative paths from the caller's cwd: $out"

"$PROMPT" lsp.servers --stop-all >/dev/null || true

echo "ok"
