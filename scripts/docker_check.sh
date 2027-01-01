#!/usr/bin/env bash
# Run the Linux CI checks in Docker, on the working tree as it is (uncommitted changes included).
#
# usage: scripts/docker_check.sh [all|release|address|undefined|thread|lint]
#        scripts/docker_check.sh producer [producer options]
#
#   all        every check below (default)
#   release    build with -Werror, then ctest
#   address, undefined, thread
#              the same, with that sanitizer
#   lint       clang-format check and clang-tidy
#   producer   build and run the real producer, for behavior only: jitter measured
#              in a container or VM is not a result
#
# Build trees are cached in the rtchan-build volume. Reset: docker volume rm rtchan-build

set -euo pipefail

case "${1:-all}" in
  all|release|address|undefined|thread|lint|producer) ;;
  -h|--help) sed -n '2,15p' "$0"; exit 0 ;;
  *) echo "unknown check: $1 (see --help)" >&2; exit 2 ;;
esac

ROOT_DIR=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
docker build --quiet --tag rtchan-ci "$ROOT_DIR" >/dev/null

# The producer refuses to run without mlockall and SCHED_FIFO; these two
# capabilities allow them, so it doesn't need --privileged.
CAPS=()
if [[ "${1:-all}" == "producer" ]]; then
  CAPS=(--cap-add SYS_NICE --cap-add IPC_LOCK)
fi

TTY=()
if [[ -t 0 && -t 1 ]]; then TTY=(-it); fi

# ${X[@]+...}: bash 3.2 (macOS) treats an empty array as unset under set -u.
exec docker run --rm ${TTY[@]+"${TTY[@]}"} ${CAPS[@]+"${CAPS[@]}"} \
  -v "$ROOT_DIR:/src:ro" -v rtchan-build:/build rtchan-ci "$@"
