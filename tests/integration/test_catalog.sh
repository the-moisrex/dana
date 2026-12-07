#!/usr/bin/env bash
# Phase 4: a clang-tidy session publishes `tool_extra`, so the catalog advertises
# the `clang-tidy`/`nolint` tools; a plain session does not. A stub `clang-tidy`
# keeps the test offline and independent of a build database.
set -euo pipefail

prompt=$1

# The dispatcher reads stdin whenever it is not a terminal. These tests
# never feed the script's own stdin, so detach it: a caller with an open
# pipe (a harness, `... | bash`) would otherwise block every invocation.
exec </dev/null

tmp=$(mktemp -d "${TMPDIR:-/tmp}/prompt-catalog.XXXXXX")
trap 'rm -rf "$tmp"' EXIT

fail() {
    echo "test_catalog: $*" >&2
    exit 1
}

mkdir -p "$tmp/bin"
cat >"$tmp/bin/clang-tidy" <<'SH'
#!/usr/bin/env bash
exit 0
SH
chmod +x "$tmp/bin/clang-tidy"
printf 'int main() { return 0; }\n' >"$tmp/a.cpp"

# A plain session hides the session-scoped tools.
plain=$("$prompt" .tools --for chat --format names)
printf '%s\n' "$plain" | grep -qx 'clang-tidy' && fail "plain session advertised clang-tidy"
printf '%s\n' "$plain" | grep -qx 'nolint' && fail "plain session advertised nolint"
printf '%s\n' "$plain" | grep -qx 'read' || fail "plain session lost an ordinary tool"

# The same catalog in native form agrees.
plain_native=$("$prompt" .tools --for native)
printf '%s' "$plain_native" | grep -q '"name":"clang-tidy"' && fail "plain native catalog advertised clang-tidy"

# A clang-tidy session publishes `tool_extra`; the next `.tools` sees it.
tidy=$(cd "$tmp" && PATH="$tmp/bin:$PATH" "$prompt" .clang-tidy "$tmp/a.cpp" .tools --for chat --format names 2>/dev/null)
printf '%s\n' "$tidy" | grep -qx 'clang-tidy' || fail "tidy session did not advertise clang-tidy"
printf '%s\n' "$tidy" | grep -qx 'nolint' || fail "tidy session did not advertise nolint"

echo "test_catalog: ok"
