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
