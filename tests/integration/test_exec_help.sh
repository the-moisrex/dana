#!/usr/bin/env bash
# `--` ends option parsing for every prompt, so `.exec -- COMMAND -h` runs the
# command instead of rendering this prompt's help. This used to be a name check
# for `.exec` in main.cpp; the universal rule keeps the dispatcher prompt-blind.
set -euo pipefail

prompt=$1

# The dispatcher reads stdin whenever it is not a terminal. These tests
# never feed the script's own stdin, so detach it: a caller with an open
# pipe (a harness, `... | bash`) would otherwise block every invocation.
exec </dev/null


fail() {
    echo "test_exec_help: $*" >&2
    exit 1
}

# Help still works without `--`.
"$prompt" .exec -h </dev/null 2>/dev/null | grep -q 'Usage: prompt' || fail ".exec -h did not render help"

# A `-h` after `--` belongs to the command: no help text, and the command runs.
out=$("$prompt" .exec -- true -h </dev/null 2>/dev/null)
[[ -z "$out" ]] || fail ".exec -- ... -h rendered help: $out"

# A command that prints its argument proves the `-h` reached it.
out=$("$prompt" .exec -- printf '%s\n' -h </dev/null 2>/dev/null)
[[ "$out" == '-h' ]] || fail ".exec -- printf -h did not pass -h through: $out"

echo "test_exec_help: ok"
