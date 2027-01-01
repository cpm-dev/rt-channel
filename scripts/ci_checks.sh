#!/usr/bin/env bash
# Runs inside the container (see Dockerfile). Start it with scripts/docker_check.sh.
# Source is read-only at /src; build trees live in the /build volume.

set -uo pipefail

build() {  # build <dir> <sanitizer or ""> <build type>
  cmake -S /src -B "/build/$1" -DCMAKE_CXX_COMPILER=g++ \
        -DSANITIZE="$2" -DCMAKE_BUILD_TYPE="$3" \
    && cmake --build "/build/$1" --parallel "$(nproc)"
}

check() {
  case "$1" in
    release) build release "" RelWithDebInfo \
               && ctest --test-dir /build/release --output-on-failure ;;
    address|undefined|thread) build "$1" "$1" RelWithDebInfo \
               && ctest --test-dir "/build/$1" --output-on-failure ;;
    lint)    build lint "" Debug \
               && clang-format --dry-run --Werror tests/*.cpp \
               && clang-tidy -p /build/lint tests/*.cpp ;;
  esac
}

case "${1:-all}" in
  all) checks=(release address undefined thread lint) ;;
  release|address|undefined|thread|lint) checks=("$1") ;;
  producer)
    shift
    build release "" RelWithDebInfo || exit 1
    exec /build/release/producer "$@" ;;
  *) echo "unknown check: $1" >&2; exit 2 ;;
esac

# Run every check even if one fails, so one run reports every problem.
failed=0
summary=""
for name in "${checks[@]}"; do
  printf '\n=== %s ===\n' "$name"
  if check "$name"; then
    summary+="PASS  $name"$'\n'
  else
    summary+="FAIL  $name"$'\n'
    failed=1
  fi
done
printf '\n%s' "$summary"
exit "$failed"
