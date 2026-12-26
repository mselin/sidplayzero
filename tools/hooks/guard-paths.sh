#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# PreToolUse path guard for file-edit tools, shared by Claude Code and Codex.
# Only the three roles below have a lane. A session with no role ("main") and any other
# agent type, the built-in ones for instance, are left to the tool's own permission rules.
# tools/path-guard-ci checks the same lanes in the commits: keep the paths in the two the same.
set -u

deny() { echo "guard-paths: $1" >&2; exit 2; }
command -v jq >/dev/null 2>&1 || deny "jq is needed to read the hook input: install jq"
# shellcheck source=tools/hooks/lib.sh
. "$(dirname "$0")/lib.sh"

role=$(hook_role) || deny "unreadable hook input"
case "$role" in
  test-author|implementer|reviewer) ;;
  *) exit 0 ;;
esac
paths=$(hook_paths) || deny "unreadable hook input"
[ -z "$paths" ] && exit 0
root=$(hook_root)
cwd=$(hook_cwd)
real_root=$(cd "$root" 2>/dev/null && pwd -P) || real_root=$root

# The path with the links in its directories followed. What does not exist yet has none.
physical() {
  local dir=${1%/*} rest=/${1##*/}
  while [ -n "$dir" ] && [ ! -d "$dir" ]; do rest=/${dir##*/}$rest; dir=${dir%/*}; done
  dir=$(cd "${dir:-/}" && pwd -P) || return 1
  echo "${dir%/}$rest"
}

check() {
  local path=$1 abs rel
  case "$path" in
    /*) abs=$path ;;
    *)  abs=${cwd:-$root}/$path ;;
  esac
  case "$abs/" in
    */../*|*/./*) deny "$path: path must not contain . or .. segments" ;;
  esac
  rel=${abs#"$root"/}
  [ "$rel" = "$abs" ] && deny "$path is outside the project"
  # The lanes hold where the file really is, not where a link makes it look to be.
  [ -L "$abs" ] && deny "$path is a symbolic link"
  abs=$(physical "$abs") || deny "$path: cannot be resolved"
  rel=${abs#"$real_root"/}
  [ "$rel" = "$abs" ] && deny "$path leads outside the project"

  case "$role" in
    test-author)
      case "$rel" in
        tests/*|tools/fixture_makers/*) ;;
        *) deny "test-author may write only tests/ and tools/fixture_makers/ (got $rel)" ;;
      esac
      ;;
    implementer)
      case "$rel" in
        # A test that passes now is taken off this list. tools/path-guard-ci sees to it that nothing is added.
        tests/waiting.tsv) ;;
        tests/*|docs/requirements.md|docs/spec.md|docs/keymap.tsv)
          deny "$rel is read-only for the implementer. If a test or the specification is wrong, stop and say why: it is a finding." ;;
        .gates/*|tools/*)
          deny "$rel is a check or its settings. If a check is wrong, stop and say why." ;;
      esac
      ;;
    reviewer)
      deny "the reviewer is read-only"
      ;;
  esac
}

while IFS= read -r p; do check "$p"; done <<<"$paths"
exit 0
