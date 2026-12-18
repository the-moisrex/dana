#!/usr/bin/env bash
set -euo pipefail

prompt=$1

# The dispatcher reads stdin whenever it is not a terminal. These tests
# never feed the script's own stdin, so detach it: a caller with an open
# pipe (a harness, `... | bash`) would otherwise block every invocation.
exec </dev/null

tmp=$(mktemp -d "${TMPDIR:-/tmp}/prompt-skill.XXXXXX")
trap 'rm -rf "$tmp"' EXIT

fail() {
    echo "test_skill: $*" >&2
    exit 1
}

export HOME="$tmp/home"
export XDG_DATA_HOME="$tmp/data"
export XDG_CONFIG_HOME="$tmp/config"
mkdir -p "$HOME"

repo="$tmp/repo"
mkdir -p "$repo/.git" "$repo/packages/app"

write_skill() {
    local dir=$1 name=$2 body=$3
    mkdir -p "$dir/$name"
    printf -- '---\nname: %s\ndescription: %s skill\n---\n%s\n' "$name" "$name" "$body" >"$dir/$name/SKILL.md"
}

write_skill "$repo/.agents/skills" project-skill "PROJECT BODY"
write_skill "$repo/.claude/skills" claude-skill "CLAUDE BODY"
write_skill "$repo/.opencode/skills" opencode-skill "OPENCODE BODY"
write_skill "$repo/packages/app/.agents/skills" nested-skill "NESTED BODY"

cd "$repo"

out=$("$prompt" .skill project-skill </dev/null)
[[ $out == *"PROJECT BODY"* ]] || fail "project .agents/skills skill was not loaded"
[[ $out == *'<skill_content name="project-skill">'* ]] || fail "skill output is not wrapped in <skill_content>"
[[ $out == *"</skill_content>"* ]] || fail "skill output is missing the closing </skill_content>"
[[ $out == *"Base directory for this skill:"* ]] || fail "skill output is missing its base directory"
[[ $out != *"description: project-skill skill"* ]] || fail "skill frontmatter should not be sent to the model"

out=$("$prompt" .skill claude-skill </dev/null)
[[ $out == *"CLAUDE BODY"* ]] || fail "project .claude/skills skill was not loaded"

# Extra file arguments embedded alongside a skill use the shared <file> framing.
printf 'extra context\n' >"$repo/extra.txt"
out=$("$prompt" .skill project-skill extra.txt </dev/null)
[[ $out == *'<file name="extra.txt">'* ]] || fail "skill file argument is not wrapped in <file>"
[[ $out == *"extra context"* ]] || fail "skill file argument was not embedded"
[[ $out == *"</file>"* ]] || fail "skill file argument is missing its closing </file>"

out=$("$prompt" .skill opencode-skill </dev/null)
[[ $out == *"OPENCODE BODY"* ]] || fail "project .opencode/skills skill was not loaded"

# A skill beside a nested working directory is found while walking up to the root.
cd "$repo/packages/app"
out=$("$prompt" .skill nested-skill </dev/null)
[[ $out == *"NESTED BODY"* ]] || fail "nested project skill was not loaded"

out=$("$prompt" .skill --complete 'nested-' </dev/null)
[[ $out == *"nested-skill"* ]] || fail "completion did not include a nested project skill"
cd "$repo"

out=$("$prompt" .skill list </dev/null)
[[ $out == *"project-skill"* ]] || fail "list did not include a project skill"

# Completion offers project-local skills too.
out=$("$prompt" .skill --complete 'project-' </dev/null)
[[ $out == *"project-skill"* ]] || fail "completion did not include a project skill"

echo "test_skill: ok"
