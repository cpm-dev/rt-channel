#!/usr/bin/env bash
# Verify, push the current branch, and open a pull request against main
# using .github/pull_request_template.md.
#
# usage: scripts/open_pr.sh [-t "title"] [-b base] [--draft] [--skip-checks] [--no-edit]
#
#   -t, --title      PR title (default: subject of the first commit on the branch)
#   -b, --base       base branch (default: main)
#   --draft          open as a draft PR
#   --skip-checks    skip the clean build + ctest + TSan run
#   --no-edit        do not open $EDITOR on the PR body before creating it
#
# Requires: git, gh (authenticated: `gh auth login`), cmake.

set -euo pipefail

ROOT_DIR=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
TEMPLATE="$ROOT_DIR/.github/pull_request_template.md"
CHECK_DIR="$ROOT_DIR/build-pr"
CHECK_TSAN_DIR="$ROOT_DIR/build-pr-tsan"

BASE="main"
TITLE=""
DRAFT=()
RUN_CHECKS=1
EDIT=1

while [[ $# -gt 0 ]]; do
  case "$1" in
    -t|--title) TITLE="$2"; shift 2 ;;
    -b|--base) BASE="$2"; shift 2 ;;
    --draft) DRAFT=(--draft); shift ;;
    --skip-checks) RUN_CHECKS=0; shift ;;
    --no-edit) EDIT=0; shift ;;
    -h|--help) sed -n '2,13p' "$0"; exit 0 ;;
    *) echo "unknown option: $1" >&2; exit 2 ;;
  esac
done

die() { echo "error: $*" >&2; exit 1; }

command -v gh >/dev/null 2>&1 || die "gh is not installed (https://cli.github.com)"
gh auth status >/dev/null 2>&1 || die "gh is not authenticated; run: gh auth login"
[[ -f "$TEMPLATE" ]] || die "missing $TEMPLATE"

cd "$ROOT_DIR"

BRANCH=$(git rev-parse --abbrev-ref HEAD)
[[ "$BRANCH" != "HEAD" ]] || die "detached HEAD; check out a branch first"
[[ "$BRANCH" != "$BASE" ]] || die "you are on $BASE; create a feature branch first"

if [[ -n "$(git status --porcelain)" ]]; then
  git status --short
  die "working tree is dirty; commit or stash first"
fi

git fetch --quiet origin "$BASE"
COMMITS=$(git log --reverse --format='- %s (%h)' "origin/$BASE..HEAD")
[[ -n "$COMMITS" ]] || die "no commits on $BRANCH that are not on origin/$BASE"

# If a PR already exists for this branch, just push and show it.
EXISTING=$(gh pr view "$BRANCH" --json url --jq .url 2>/dev/null || true)

if [[ "$RUN_CHECKS" -eq 1 ]]; then
  # Fresh build directories every time: a stale build dir is how a
  # broken header slipped through before.
  echo "==> clean build + tests"
  rm -rf "$CHECK_DIR" "$CHECK_TSAN_DIR"
  cmake -S . -B "$CHECK_DIR" -DCMAKE_BUILD_TYPE=RelWithDebInfo >/dev/null
  cmake --build "$CHECK_DIR" --parallel
  ctest --test-dir "$CHECK_DIR" --output-on-failure

  echo "==> thread sanitizer"
  cmake -S . -B "$CHECK_TSAN_DIR" -DSANITIZE=thread -DCMAKE_BUILD_TYPE=RelWithDebInfo >/dev/null
  cmake --build "$CHECK_TSAN_DIR" --parallel
  ctest --test-dir "$CHECK_TSAN_DIR" --output-on-failure

  if command -v clang-format >/dev/null 2>&1; then
    echo "==> format check"
    "$ROOT_DIR/scripts/pre_commit.sh" check
  else
    echo "==> clang-format not installed; skipping format check (CI will run it)"
  fi
fi

echo "==> pushing $BRANCH"
git push -u origin "$BRANCH"

if [[ -n "$EXISTING" ]]; then
  echo "PR already open: $EXISTING"
  exit 0
fi

[[ -n "$TITLE" ]] || TITLE=$(git log --reverse --format=%s "origin/$BASE..HEAD" | head -n1)

BODY_FILE=$(mktemp "${TMPDIR:-/tmp}/rtchan-pr.XXXXXX")
trap 'rm -f "$BODY_FILE"' EXIT

{
  cat "$TEMPLATE"
  echo
  echo "## Commits"
  echo
  echo "$COMMITS"
  echo
  echo '```'
  git diff --stat "origin/$BASE...HEAD"
  echo '```'
} >"$BODY_FILE"

if [[ "$RUN_CHECKS" -eq 1 ]]; then
  # Tick the boxes this script actually verified.
  sed -i.bak \
    -e 's/^- \[ \] Clean build (`rm -rf build`)/- [x] Clean build (`rm -rf build`)/' \
    -e 's/^- \[ \] `ctest` passes$/- [x] `ctest` passes/' \
    -e 's/^- \[ \] `ctest` passes under/- [x] `ctest` passes under/' \
    "$BODY_FILE"
  rm -f "$BODY_FILE.bak"
fi

if [[ "$EDIT" -eq 1 ]]; then
  "${VISUAL:-${EDITOR:-vi}}" "$BODY_FILE"
fi

echo "==> creating PR: $TITLE"
gh pr create --base "$BASE" --head "$BRANCH" --title "$TITLE" \
  --body-file "$BODY_FILE" ${DRAFT[@]+"${DRAFT[@]}"}
