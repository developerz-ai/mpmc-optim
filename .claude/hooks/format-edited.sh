#!/usr/bin/env bash
# PostToolUse hook: formats the one file an agent just edited. The gate checks the same formatting,
# so a missing tool costs nothing here. Silent on success. Exit 2 hands the error back to the agent.
set -uo pipefail

command -v jq >/dev/null || exit 0
file=$(jq -r '.tool_input.file_path // empty' 2>/dev/null) || exit 0
root=$(realpath "${CLAUDE_PROJECT_DIR:-$(dirname "${BASH_SOURCE[0]}")/../..}") || exit 0
[[ -f $file ]] && file=$(realpath "$file") && [[ $file == "$root"/* ]] || exit 0

case ${file#"$root"/} in
  build/* | node_modules/* | .claude/worktrees/*) exit 0 ;;
  *.hpp | *.cpp)
    # Another major version formats differently and would fight the gate.
    tool=$(command -v clang-format-22 || command -v clang-format) || exit 0
    [[ $("$tool" --version) == *"version 22."* ]] || exit 0
    format=("$tool" -i --style=file)
    ;;
  scripts/*.ts)
    format=("$root/node_modules/.bin/biome" format --write --log-level=error)
    [[ -x ${format[0]} ]] || exit 0
    ;;
  *) exit 0 ;;
esac

cd "$root" || exit 0
if ! output=$("${format[@]}" "$file" 2>&1); then
  printf 'format-edited: %s\n%s\n' "$file" "$(head -n 20 <<<"$output")" >&2
  exit 2
fi
