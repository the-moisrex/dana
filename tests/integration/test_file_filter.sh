#!/usr/bin/env bash
# End-to-end chain-level file filtering: `.files.exclude` drops files from every
# later file prompt, `.files.scope` restricts the search root, and the fzf picker
# (stubbed) feeds the exclusion.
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
mkdir -p src tests
printf 'int a;\n' > src/a.cpp
printf 'int b;\n' > src/b.test.cpp
printf 'int t;\n' > tests/t.cpp
printf 'readme\n' > README.md
git add -A
git -c user.email=t@t -c user.name=t commit -qm init

# A stub fzf that picks the first candidate, so the picker path is testable
# without a terminal.
stub=$(mktemp -d)
printf '#!/bin/sh\nhead -1\n' > "$stub/fzf"
chmod +x "$stub/fzf"

fail=0
check() {
    local what=$1 want=$2 got=$3
    if [ "$got" != "$want" ]; then
        echo "FAIL: $what (want $want, got $got)" >&2
        fail=1
    fi
}

# A basename glob excludes the matching file everywhere it appears.
out=$("$prompt" .files.exclude '*.test.cpp' .files src 2>/dev/null)
check "exclude glob: File count" 1 "$(printf '%s\n' "$out" | grep -c '^File')"
check "exclude glob: kept a.cpp" 1 "$(printf '%s\n' "$out" | grep -c '^File src/a[.]cpp$')"

# A directory pattern excludes its whole subtree, and exclusions accumulate.
out=$("$prompt" .files.exclude tests .files.exclude '*.test.cpp' .files src tests 2>/dev/null)
check "exclude dir+glob: File count" 1 "$(printf '%s\n' "$out" | grep -c '^File')"

# `.files.scope` resolves a relative FILE argument under it.
out=$("$prompt" .files.scope src .files a.cpp 2>/dev/null)
check "scope resolves relative arg" 1 "$(printf '%s\n' "$out" | grep -c '^File src/a[.]cpp$')"

# `.files.scope` becomes the default search path for `.grep` and `.glob`.
check "scope default grep path" 1 "$("$prompt" .files.scope tests .grep int 2>/dev/null | grep -c 'tests/t[.]cpp:')"
check "scope default glob path" 1 "$("$prompt" .files.scope tests .glob '*.cpp' 2>/dev/null | grep -c 'tests/t[.]cpp$')"

# `.read.grep` honours the exclusions.
out=$("$prompt" .files.exclude '*.test.cpp' .read.grep int 2>/dev/null)
check "read.grep excludes b.test.cpp" 0 "$(printf '%s\n' "$out" | grep -c 'b[.]test[.]cpp')"

# `.git-dirty` and `.git.diff` honour the exclusions.
printf 'int c;\n' >> src/a.cpp
check "git-dirty excludes the only change" 1 "$("$prompt" .files.exclude src/a.cpp .git-dirty 2>&1 | grep -c 'No changes found')"
check "git.diff excludes the only change" 1 "$("$prompt" .files.exclude src/a.cpp .git.diff 2>&1 | grep -c 'No changes found')"

# The fzf picker: the first candidate (README.md) is excluded. The test has no
# tty, so force the picker explicitly.
out=$(PROMPT_FORCE_PICKER=1 PATH="$stub:$PATH" "$prompt" .files.exclude .files . 2>/dev/null)
check "fzf pick excludes README" 0 "$(printf '%s\n' "$out" | grep -c '^File README[.]md$')"
check "fzf pick keeps the rest" 3 "$(printf '%s\n' "$out" | grep -c '^File')"

# `--clear` drops every exclusion.
out=$("$prompt" .files.exclude '*.test.cpp' .files.exclude --clear .files src 2>/dev/null)
check "clear restores the file" 2 "$(printf '%s\n' "$out" | grep -c '^File')"

# Filters are batch-global, not positional: a filter written after a file
# prompt still applies to it (the dispatcher runs filter steps first).
out=$("$prompt" .files src/a.cpp src/b.test.cpp .files.exclude '*.test.cpp' 2>/dev/null)
check "exclude after file prompt: kept a.cpp" 1 "$(printf '%s\n' "$out" | grep -c '^File src/a[.]cpp$')"
check "exclude after file prompt: dropped b.test.cpp" 0 "$(printf '%s\n' "$out" | grep -c 'b[.]test[.]cpp')"

out=$("$prompt" .files src/a.cpp .files.scope tests .glob '*.cpp' 2>/dev/null)
check "scope after file prompt: glob under tests" 1 "$(printf '%s\n' "$out" | grep -c '^/.*tests/t[.]cpp$')"
check "scope after file prompt: glob not src" 0 "$(printf '%s\n' "$out" | grep -c '^/.*src/a[.]cpp$')"

# Without a tty (and without the force override) the picker must not run: the
# ACP agent/TUI has a piped stdin, where fzf would take over or hang.
marker="$stub/fzf-ran"
printf '#!/bin/sh\ntouch "%s"\nhead -1\n' "$marker" > "$stub/fzf"
chmod +x "$stub/fzf"
out=$(PATH="$stub:$PATH" "$prompt" .files 2>/dev/null)
check "picker skipped without a tty" 0 "$(test -e "$marker" && echo 1 || echo 0)"

# Directory arguments in a Git repository select only tracked files by default;
# `+all` opts into walking untracked/ignored files and skips binary content.
printf 'untracked\n' > untracked.txt
printf 'ignored.log\n' > .gitignore
printf 'ignored\n' > ignored.log
mkdir -p build
printf 'int generated;\n' > build/gen.cpp
printf '\0binary\n' > bin.dat

out=$("$prompt" .files . 2>/dev/null)
check "tracked dir: File count" 4 "$(printf '%s\n' "$out" | grep -c '^File')"
check "tracked dir: drops untracked" 0 "$(printf '%s\n' "$out" | grep -c 'untracked[.]txt')"
check "tracked dir: drops ignored" 0 "$(printf '%s\n' "$out" | grep -c 'ignored[.]log')"

out=$("$prompt" .files . +all 2>/dev/null)
check "+all dir: keeps untracked" 1 "$(printf '%s\n' "$out" | grep -c '^File untracked[.]txt$')"
check "+all dir: keeps ignored" 1 "$(printf '%s\n' "$out" | grep -c '^File ignored[.]log$')"
check "+all dir: walks build" 1 "$(printf '%s\n' "$out" | grep -c '^File build/gen[.]cpp$')"
check "+all dir: skips binary" 0 "$(printf '%s\n' "$out" | grep -c 'bin[.]dat')"

rm -rf "$stub"
if [ "$fail" -ne 0 ]; then
    exit 1
fi
echo "file_filter: ok"

# `.files.only` restricts every later file prompt to its patterns.
out=$("$prompt" .files.only src .files . 2>/dev/null)
check "only dir: File count" 2 "$(printf '%s\n' "$out" | grep -c '^File')"
check "only dir: kept a.cpp" 1 "$(printf '%s\n' "$out" | grep -c '^File src/a[.]cpp$')"

# Patterns in one invocation are OR-ed; repeated invocations are AND-ed.
out=$("$prompt" .files.only src .files.only '*.test.cpp' .files . 2>/dev/null)
check "only AND: File count" 1 "$(printf '%s\n' "$out" | grep -c '^File')"
check "only AND: kept b.test.cpp" 1 "$(printf '%s\n' "$out" | grep -c '^File src/b[.]test[.]cpp$')"

# An exclusion still wins over an inclusion.
out=$("$prompt" .files.only src .files.exclude '*.test.cpp' .files . 2>/dev/null)
check "only + exclude: File count" 1 "$(printf '%s\n' "$out" | grep -c '^File')"
check "only + exclude: kept a.cpp" 1 "$(printf '%s\n' "$out" | grep -c '^File src/a[.]cpp$')"

# `--clear` drops every include group.
out=$("$prompt" .files.only src .files.only --clear .files . 2>/dev/null)
check "only --clear: File count" 4 "$(printf '%s\n' "$out" | grep -c '^File')"

# `--list` prints the effective groups.
out=$("$prompt" .files.only src .files.only '*.cpp' .files.only --list 2>&1)
check "only --list: first group" 1 "$(printf '%s\n' "$out" | grep -c '^  src$')"
check "only --list: second group" 1 "$(printf '%s\n' "$out" | grep -c '^  [*][.]cpp$')"
