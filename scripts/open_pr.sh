#!/usr/bin/env bash
# Push the current branch and open a pull request against main
# using .github/pull_request_template.md.
#
# usage: scripts/open_pr.sh [-t "title"] [-b base] [--draft] [--hardware where] [--no-edit]
#
#   -t, --title      PR title (default: subject of the first commit on the branch)
#   -b, --base       base branch (default: main)
#   --draft          open as a draft PR
#   --hardware WHERE after opening the PR, run hardware.yml on: cloud, pi or both
#   --no-edit        do not open $EDITOR on the PR body before creating it
#
# Requires: git, gh (authenticated: `gh auth login`).

set -euo pipefail

ROOT_DIR=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
TEMPLATE="$ROOT_DIR/.github/pull_request_template.md"

BASE="main"
TITLE=""
DRAFT=()
HARDWARE=""
EDIT=1

while [[ $# -gt 0 ]]; do
  case "$1" in
    -t|--title) TITLE="$2"; shift 2 ;;
    -b|--base) BASE="$2"; shift 2 ;;
    --draft) DRAFT=(--draft); shift ;;
    --hardware) HARDWARE="${2:-missing}"; shift; shift || true ;;
    --no-edit) EDIT=0; shift ;;
    -h|--help) sed -n '2,13p' "$0"; exit 0 ;;
    *) echo "unknown option: $1" >&2; exit 2 ;;
  esac
done

die() { echo "error: $*" >&2; exit 1; }

case "$HARDWARE" in
  ""|cloud|pi|both) ;;
  *) die "--hardware expects cloud, pi or both" ;;
esac

cd "$ROOT_DIR"

# --- preflight ---
command -v gh >/dev/null || die "gh is not installed"
gh auth status >/dev/null 2>&1 || die "gh is not authenticated; run: gh auth login"
[[ -f "$TEMPLATE" ]] || die "missing PR template: $TEMPLATE"

BRANCH=$(git symbolic-ref --quiet --short HEAD) || die "detached HEAD; check out a branch"
[[ "$BRANCH" != "$BASE" ]] || die "you are on $BASE; create a feature branch first"
git diff --quiet HEAD || die "uncommitted changes; commit or stash them first"

git fetch --quiet origin "+refs/heads/$BASE:refs/remotes/origin/$BASE"
RANGE="origin/$BASE..HEAD"
[[ $(git rev-list --count "$RANGE") -gt 0 ]] || die "no commits on $BRANCH that are not in $BASE"

if [[ -z "$TITLE" ]]; then
  TITLE=$(git log --reverse --format=%s "$RANGE" | sed -n '1p')
fi

# --- PR body: the template, with the commit list added under "## Changes" ---
BODY=$(mktemp)
trap 'rm -f "$BODY"' EXIT
while IFS= read -r line || [[ -n "$line" ]]; do
  printf '%s\n' "$line"
  if [[ "$line" == "## Changes"* ]]; then
    printf '\n'
    git log --reverse --format='- %s' "$RANGE"
  fi
done < "$TEMPLATE" > "$BODY"

if [[ $EDIT -eq 1 ]]; then
  ${EDITOR:-vi} "$BODY"
fi

# --- push and create ---
git push -u origin "$BRANCH"
# ${DRAFT[@]+...}: bash 3.2 (macOS) treats an empty array as unset under set -u.
gh pr create --base "$BASE" --head "$BRANCH" --title "$TITLE" \
  --body-file "$BODY" ${DRAFT[@]+"${DRAFT[@]}"}

# --- optional hardware run ---
# Uses the workflow from main, and tests this branch.
if [[ -n "$HARDWARE" ]]; then
  gh workflow run hardware.yml --ref main -f target="$HARDWARE" -f ref="$BRANCH" \
    || die "the PR is open, but the hardware run did not start (is hardware.yml on main?)"
  echo "hardware run started: gh run list --workflow hardware.yml"
fi