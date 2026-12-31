#!/usr/bin/env bash
# Measure wakeup jitter under a noisy neighbor, in one isolation configuration (SPEC 7).
#
# usage: sudo scripts/run_experiment.sh none|cgroup|dedicated [seconds] [repetitions]
#
#   none       producer unpinned, stress-ng everywhere
#   cgroup     the same, with stress-ng limited to half the CPU time by cgroup v2 cpu.max
#   dedicated  producer pinned to an isolated CPU, interrupts steered off it
#
# Defaults: 600 seconds, 3 repetitions. Build first, as your normal user, into build/.
# "dedicated" needs isolcpus on the kernel command line; the other two must run without
# it, or the scheduler would keep the noise off that CPU for them too. See docs/pi-setup.md.
#
# Output in results/: CONFIG-N.csv, CONFIG-N.txt (monitor summary), environment-CONFIG.txt.

set -euo pipefail

usage() { sed -n '2,14p' "$0"; }
die() { echo "error: $*" >&2; exit 1; }

CONFIG="${1:-}"
SECONDS_PER_RUN="${2:-600}"
REPETITIONS="${3:-3}"
CPU=3  # the CPU that docs/pi-setup.md isolates

case "$CONFIG" in
  none|cgroup|dedicated) ;;
  -h|--help) usage; exit 0 ;;
  *) usage >&2; exit 2 ;;
esac
[[ "$SECONDS_PER_RUN" =~ ^[1-9][0-9]*$ ]] || die "seconds must be a positive number"
[[ "$REPETITIONS" =~ ^[1-9][0-9]*$ ]] || die "repetitions must be a positive number"

ROOT_DIR=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
BUILD_DIR="${BUILD_DIR:-$ROOT_DIR/build}"
RESULTS_DIR="${RESULTS_DIR:-$ROOT_DIR/results}"
CGROUP=/sys/fs/cgroup/rtchan-noise
SEGMENT=/rtchan_experiment
CPUS=$(nproc --all)

# --- preflight ---
[[ $EUID -eq 0 ]] || die "run as root: it sets cgroups, IRQ affinity and real-time priority"
command -v stress-ng >/dev/null || die "stress-ng is not installed"
[[ -x "$BUILD_DIR/producer" && -x "$BUILD_DIR/monitor" ]] || die "no binaries in $BUILD_DIR; build first"

ISOLATED=$(cat /sys/devices/system/cpu/isolated)
if [[ "$CONFIG" == dedicated ]]; then
  [[ "$ISOLATED" == "$CPU" ]] || die "CPU $CPU is not isolated (isolated: '${ISOLATED:-none}'); see docs/pi-setup.md"
else
  [[ -z "$ISOLATED" ]] || die "CPU $ISOLATED is isolated; reboot without isolcpus to measure '$CONFIG'"
fi
if [[ "$CONFIG" == cgroup ]]; then
  [[ $(stat -fc %T /sys/fs/cgroup) == cgroup2fs ]] || die "cgroup v2 is not mounted at /sys/fs/cgroup"
fi

# Old runs would be mixed with new ones when plotting, and are too slow to redo to overwrite.
if compgen -G "$RESULTS_DIR/$CONFIG-[0-9]*.csv" >/dev/null; then
  die "$RESULTS_DIR already has $CONFIG runs; move them away first"
fi

# --- cleanup: runs on every exit, so an interrupted run leaves the machine as it was ---
NOISE_PID=""
PRODUCER_PID=""
MONITOR_PID=""
SAVED_IRQS=()
WORK_DIR=$(mktemp -d /dev/shm/rtchan.XXXXXX)

stop() {  # stop <pid>: ask it to stop, and wait for it
  if [[ -n "$1" ]]; then
    kill "$1" 2>/dev/null || true
    wait "$1" 2>/dev/null || true
  fi
}

cleanup() {
  stop "$MONITOR_PID"
  stop "$PRODUCER_PID"
  stop "$NOISE_PID"
  if [[ -d "$CGROUP" ]]; then rmdir "$CGROUP" || true; fi
  local entry
  for entry in ${SAVED_IRQS[@]+"${SAVED_IRQS[@]}"}; do
    echo "${entry#*=}" > "${entry%%=*}" 2>/dev/null || true
  done
  rm -rf "$WORK_DIR"
}
trap cleanup EXIT
trap 'exit 130' INT TERM

# --- isolation ---
PRODUCER_CPU=-1
if [[ "$CONFIG" == dedicated ]]; then
  PRODUCER_CPU=$CPU
  others=$(seq 0 $((CPUS - 1)) | grep -vx "$CPU" | paste -sd,)
  fixed=0
  for file in /proc/irq/*/smp_affinity_list; do
    before=$(cat "$file")
    if echo "$others" 2>/dev/null > "$file"; then
      SAVED_IRQS+=("$file=$before")
    else
      fixed=$((fixed + 1))  # per-CPU interrupts can't be moved
    fi
  done
  echo "moved ${#SAVED_IRQS[@]} interrupts off CPU $CPU; $fixed can't be moved"
elif [[ "$CONFIG" == cgroup ]]; then
  echo +cpu > /sys/fs/cgroup/cgroup.subtree_control
  mkdir "$CGROUP"
  echo "$((CPUS * 50000)) 100000" > "$CGROUP/cpu.max"
fi

# --- environment ---
cached() { sed -n "s/^$1:[^=]*=//p" "$BUILD_DIR/CMakeCache.txt"; }
model() {
  if [[ -r /proc/device-tree/model ]]; then tr -d '\0' < /proc/device-tree/model
  else sed -n 's/^model name[^:]*: //p' /proc/cpuinfo | sed -n 1p; fi
}
BUILD_TYPE=$(cached CMAKE_BUILD_TYPE)
OWNER=$(stat -c %u:%g "$ROOT_DIR")
mkdir -p "$RESULTS_DIR"
ENVIRONMENT="$RESULTS_DIR/environment-$CONFIG.txt"
{
  echo "date:      $(date -u +%Y-%m-%dT%H:%M:%SZ)"
  echo "config:    $CONFIG, $REPETITIONS x $SECONDS_PER_RUN s"
  echo "commit:    $(git -c safe.directory="$ROOT_DIR" -C "$ROOT_DIR" describe --always --dirty 2>/dev/null || echo unknown)"
  echo "model:     $(model)"
  echo "kernel:    $(uname -srvm)"
  echo "realtime:  $(cat /sys/kernel/realtime 2>/dev/null || echo 0)"
  echo "cmdline:   $(cat /proc/cmdline)"
  echo "governor:  $(cat /sys/devices/system/cpu/cpu0/cpufreq/scaling_governor 2>/dev/null || echo unknown)"
  echo "compiler:  $("$(cached CMAKE_CXX_COMPILER)" --version | sed -n 1p)"
  echo "build:     ${BUILD_TYPE:-Release (CMakeLists default)}"
  echo "stress-ng: $(stress-ng --version)"
} > "$ENVIRONMENT"

# --- noise ---
# --timeout is a backstop in case this script is killed before cleanup.
(
  if [[ "$CONFIG" == cgroup ]]; then echo "$BASHPID" > "$CGROUP/cgroup.procs"; fi
  cd "$WORK_DIR"
  exec stress-ng --quiet --cpu "$CPUS" --io 2 --vm 1 --timeout "$((REPETITIONS * (SECONDS_PER_RUN + 10) + 60))"
) &
NOISE_PID=$!
sleep 2

# --- runs ---
for ((n = 1; n <= REPETITIONS; n++)); do
  echo "== $CONFIG, run $n of $REPETITIONS ($SECONDS_PER_RUN s)"
  kill -0 "$NOISE_PID" 2>/dev/null || die "stress-ng is not running; the numbers would be meaningless"

  # The monitor starts first and stops first, so it sees neither a backlog nor a dead producer.
  # The CSV goes to memory: a slow disk could stall the monitor and cause lost cycles.
  "$BUILD_DIR/monitor" --name "$SEGMENT" --duration-s "$SECONDS_PER_RUN" \
    --csv "$WORK_DIR/run.csv" > "$WORK_DIR/run.txt" &
  MONITOR_PID=$!
  "$BUILD_DIR/producer" --name "$SEGMENT" --cpu "$PRODUCER_CPU" > "$WORK_DIR/producer.txt" &
  PRODUCER_PID=$!

  wait "$MONITOR_PID" || die "the monitor failed"
  MONITOR_PID=""
  kill "$PRODUCER_PID" 2>/dev/null || die "the producer stopped early; see its error above"
  wait "$PRODUCER_PID" || die "the producer failed"
  PRODUCER_PID=""

  cat "$WORK_DIR/run.txt"
  grep -qx 'dead events: 0' "$WORK_DIR/run.txt" || die "the monitor saw a dead producer; discard this run"
  mv "$WORK_DIR/run.csv" "$RESULTS_DIR/$CONFIG-$n.csv"
  mv "$WORK_DIR/run.txt" "$RESULTS_DIR/$CONFIG-$n.txt"
done

chown -R "$OWNER" "$RESULTS_DIR"
echo "done: $RESULTS_DIR/$CONFIG-*.csv. Next: python3 scripts/plot_latency.py"
