#!/usr/bin/env bash
set -euo pipefail

PROMPT="$1"

exec </dev/null

tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT

export PROMPT_SYMBOL_CACHE_DIR="$tmp/cache"

cat > "$tmp/main.cpp" <<'EOF'
int helper() {
    return 1;
}

int main() {
    return helper();
}
EOF

cat > "$tmp/script.py" <<'EOF'
def greet(name):
    return name

def main():
    return greet("x")
EOF

cat > "$tmp/broken.py" <<'EOF'
def broken(:
    pass
EOF

cd "$tmp"

fail() {
    echo "FAIL: $1" >&2
    exit 1
}

# Forced offline symbols and outline.
out="$("$PROMPT" lsp.symbols --file main.cpp --fallback force 2>"$tmp/err")"
echo "$out" | grep -q 'main.cpp:1:5: function helper' || fail "fallback document symbols: $out"
echo "$out" | grep -q 'main.cpp:5:5: function main' || fail "fallback document symbols main: $out"
grep -q 'using tree-sitter fallback' "$tmp/err" || fail "fallback note is reported on stderr"

# Workspace symbols.
out="$("$PROMPT" lsp.symbols helper --fallback force --json 2>/dev/null)"
echo "$out" | grep -q '"name": "helper"' || fail "fallback workspace symbols: $out"
echo "$out" | grep -q '"source": "tree-sitter"' || fail "fallback JSON marks its source: $out"

# Definition by position and by name.
out="$("$PROMPT" lsp.definition main.cpp:6:12 --fallback force 2>/dev/null)"
echo "$out" | grep -q 'main.cpp:1:5' || fail "fallback definition: $out"
out="$("$PROMPT" lsp.definition --symbol helper --fallback force 2>/dev/null)"
echo "$out" | grep -q 'main.cpp:1:5' || fail "fallback named definition: $out"

# References exclude the declaration unless asked.
out="$("$PROMPT" lsp.references main.cpp:1:5 --fallback force 2>/dev/null)"
[ "$(printf '%s\n' "$out" | wc -l)" -eq 1 ] || fail "fallback references: $out"
echo "$out" | grep -q 'main.cpp:6:12' || fail "fallback reference location: $out"
out="$("$PROMPT" lsp.references main.cpp:1:5 --include-declaration --fallback force 2>/dev/null)"
[ "$(printf '%s\n' "$out" | wc -l)" -eq 2 ] || fail "fallback references with declaration: $out"

# Hover returns the enclosing signature.
out="$("$PROMPT" lsp.hover main.cpp:6:12 --fallback force 2>/dev/null)"
echo "$out" | grep -q 'int helper()' || fail "fallback hover: $out"
out="$("$PROMPT" lsp.hover --symbol helper --fallback force --json 2>/dev/null)"
echo "$out" | grep -q '"value": "int helper()"' || fail "fallback hover JSON: $out"

# Python fallback works without any server.
out="$("$PROMPT" lsp.definition script.py:5:12 --fallback force 2>/dev/null)"
echo "$out" | grep -q 'script.py:1:5' || fail "python fallback definition: $out"

# Syntax diagnostics from tree-sitter ERROR/MISSING nodes.
out="$("$PROMPT" lsp.diagnostics broken.py --fallback force 2>/dev/null)"
echo "$out" | grep -q 'broken.py:' || fail "fallback diagnostics: $out"
echo "$out" | grep -q 'error' || fail "fallback diagnostics severity: $out"
out="$("$PROMPT" lsp.diagnostics broken.py --fallback force --json 2>/dev/null)"
echo "$out" | grep -q '"source": "tree-sitter"' || fail "fallback diagnostics JSON source: $out"

# Chain composition works offline too.
out="$("$PROMPT" .read main.cpp .lsp.hover --line 5 --col 11 --fallback force 2>/dev/null)"
echo "$out" | grep -q 'int helper()' || fail "chain fallback hover: $out"

# An unavailable server falls back automatically.
out="$("$PROMPT" lsp.definition main.cpp:6:12 --server /nonexistent --fallback auto 2>"$tmp/err")"
echo "$out" | grep -q 'main.cpp:1:5' || fail "automatic fallback on unavailable server: $out"
grep -q 'using tree-sitter fallback' "$tmp/err" || fail "automatic fallback note: $(cat "$tmp/err")"

# --fallback off preserves the hard error.
if "$PROMPT" lsp.definition main.cpp:6:12 --server /nonexistent --fallback off >/dev/null 2>&1; then
    fail "--fallback off should fail when the server is unavailable"
fi

echo "ok"
