#!/usr/bin/env bash
# File-producing prompts frame each embedded file (or directory listing) with
# explicit <file name="...">...</file> / <directory name="...">...</directory>
# delimiters so chain context has unambiguous boundaries.
set -u

prompt=$1

# The dispatcher reads stdin whenever it is not a terminal. These tests
# never feed the script's own stdin, so detach it: a caller with an open
# pipe (a harness, `... | bash`) would otherwise block every invocation.
exec </dev/null

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

cd "$work" || exit 1
git init -q
mkdir -p src
printf 'alpha\nbeta\n' > a.txt
printf 'int b;\n' > src/b.cpp
printf '# Agents\n' > AGENTS.md
git add -A
git -c user.email=t@t -c user.name=t commit -qm init
printf 'changed\n' >> a.txt

fail=0
check() {
    local what=$1 want=$2 got=$3
    if [ "$got" != "$want" ]; then
        echo "FAIL: $what (want $want, got $got)" >&2
        fail=1
    fi
}

# .files wraps each file individually while keeping the existing inner header.
out=$("$prompt" .files a.txt src/b.cpp 2>/dev/null)
check "files: a.txt open tag" 1 "$(printf '%s\n' "$out" | grep -c '^<file name="a\.txt">$')"
check "files: b.cpp open tag" 1 "$(printf '%s\n' "$out" | grep -c '^<file name="src/b\.cpp">$')"
check "files: closing tags" 2 "$(printf '%s\n' "$out" | grep -c '^</file>$')"
check "files: inner header kept" 1 "$(printf '%s\n' "$out" | grep -c '^File a\.txt$')"

# .read wraps numbered output too.
out=$("$prompt" .read a.txt 2>/dev/null)
check "read: open tag" 1 "$(printf '%s\n' "$out" | grep -c '^<file name="a\.txt">$')"
check "read: closing tag" 1 "$(printf '%s\n' "$out" | grep -c '^</file>$')"
check "read: inner header kept" 1 "$(printf '%s\n' "$out" | grep -c '^Read file a\.txt')"

# .files.grep and .read.grep delegate and inherit the framing.
out=$("$prompt" .files.grep alpha 2>/dev/null)
check "files.grep: open tag" 1 "$(printf '%s\n' "$out" | grep -c '^<file name="a\.txt">$')"
check "files.grep: closing tag" 1 "$(printf '%s\n' "$out" | grep -c '^</file>$')"

out=$("$prompt" .read.grep alpha 2>/dev/null)
check "read.grep: open tag" 1 "$(printf '%s\n' "$out" | grep -c '^<file name=.*a\.txt">$')"
check "read.grep: closing tag" 1 "$(printf '%s\n' "$out" | grep -c '^</file>$')"

# Directory listings and stdin use the same explicit framing.
out=$("$prompt" .read src 2>/dev/null)
check "read dir: open tag" 1 "$(printf '%s\n' "$out" | grep -c '^<directory name="src">$')"
check "read dir: closing tag" 1 "$(printf '%s\n' "$out" | grep -c '^</directory>$')"

out=$(printf 'piped\n' | "$prompt" .read 2>/dev/null)
check "read stdin: open tag" 1 "$(printf '%s\n' "$out" | grep -c '^<file name="stdin">$')"
check "read stdin: closing tag" 1 "$(printf '%s\n' "$out" | grep -c '^</file>$')"

# Other file-embedding prompts share the wrapper.
out=$("$prompt" .git-dirty --full-diff 2>/dev/null)
check "git-dirty: open tag" 1 "$(printf '%s\n' "$out" | grep -c '^<file name="a\.txt">$')"
check "git-dirty: closing tag" 1 "$(printf '%s\n' "$out" | grep -c '^</file>$')"

out=$("$prompt" .compress a.txt 2>/dev/null)
check "compress: open tag" 1 "$(printf '%s\n' "$out" | grep -c '^<file name="a\.txt">$')"
check "compress: closing tag" 1 "$(printf '%s\n' "$out" | grep -c '^</file>$')"

out=$("$prompt" .agents 2>/dev/null)
check "agents: open tag" 1 "$(printf '%s\n' "$out" | grep -c '^<file name="AGENTS\.md">$')"
check "agents: closing tag" 1 "$(printf '%s\n' "$out" | grep -c '^</file>$')"

if [ "$fail" -ne 0 ]; then
    exit 1
fi
echo "file_framing: ok"
