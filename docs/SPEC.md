# rt-channel specification

Status: draft v1. This file is the source of truth for behavior. When code and spec disagree,
either the code is wrong or the spec changes first, in its own PR.

## 1. Purpose

Move fixed-size messages from a 10 ms periodic real-time task to a monitor process through a
lock-free ring in POSIX shared memory. Detect missed deadlines, a dead producer, a lagging
monitor and stale segments. Measure wakeup jitter under three isolation configurations and
publish the numbers.

### Non-goals

- More than one producer or one consumer per segment.
- Variable-size messages, or any transport other than shared memory.
- Running the producer and monitor on macOS. The library and unit tests build and pass there;
  the two executables are Linux-only (`SCHED_FIFO`, `clock_nanosleep`, `mlockall`).
- Anything in README "Next steps" (Yocto, Go supervisor, Zephyr island, cross-VM).

## 2. Components

| Component | File | Status |
| --- | --- | --- |
| SPSC ring | `include/rtchan/spsc_ring.hpp` | Done |
| Message | `include/rtchan/message.hpp` | Done |
| Shared-memory segment | `include/rtchan/shm.hpp` | Done |
| CRC-8, rolling counter | `include/rtchan/crc8.hpp`, `counter.hpp` | Done |
| Producer | `src/producer.cpp` | Not started |
| Monitor | `src/monitor.cpp` | Not started |
| Experiment + plots | `scripts/run_experiment.sh`, `scripts/plot_latency.py` | Not started |

## 3. Shared data

All times are `CLOCK_MONOTONIC` nanoseconds. Both processes run on one machine, so their
timestamps are directly comparable.

`Message` (40 bytes, part of the shared-memory ABI; changing it bumps `kShmVersion`):

| Field | Meaning |
| --- | --- |
| `seq` | Cycle number, starting at 0, incremented **every** cycle, including cycles whose push failed |
| `t_sched_ns` | Scheduled release time of this cycle |
| `t_wake_ns` | Time the producer actually woke |
| `t_send_ns` | Time just before `try_push` |
| `flags` | `kFlagOverrun` if this cycle started late enough to miss a release (see 4.3) |
| `crc` | CRC-8 over `seq`, `t_sched_ns`, `t_wake_ns`, `t_send_ns`, `flags`, field by field in little-endian, never over raw struct bytes |
| `reserved` | Zero |

Segment: `ShmHeader` (magic, version, producer pid, instance id), a `heartbeat` counter and the
ring. Ring capacity: 256 messages (2.56 s of history at 10 ms).

## 4. Producer

### 4.1 Startup

1. Parse options: `--name` (default `/rtchan`), `--period-ms` (default 10), `--priority`
   (default 80), `--cpu` (optional pin), `--duration-s` (default: run until signalled).
2. `mlockall(MCL_CURRENT | MCL_FUTURE)`.
3. Set `SCHED_FIFO` at `--priority`. If not permitted, warn on stderr and continue at normal
   priority. Measurements taken this way are labelled invalid by the experiment script.
4. Pin to `--cpu` if given.
5. Open the segment as producer. If another live producer owns it, exit with code 2.
6. Pre-fault the stack and touch everything the loop uses before the first release.

### 4.2 Loop

Release times are absolute: `t_sched(n) = t_start + n * period`. Each cycle:

1. `clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, t_sched)`.
2. Read `t_wake`. Fill the message and compute the CRC. Read `t_send` and `try_push`.
3. Increment `heartbeat` (release), **whether or not the push succeeded**. A full ring means
   the monitor is behind, not that the producer is dead; the heartbeat keeps those apart.
4. Count failed pushes locally. Never block, retry, allocate, log or make a syscall other than
   the clock calls in the loop.

### 4.3 Overrun

If `t_wake >= t_sched + period`, the next release has already passed. Set `kFlagOverrun` on
this cycle's message, skip the releases that already passed (`seq` jumps by the number
skipped, so the monitor sees them as lost cycles) and continue from the next future release.
Never sleep for a negative time and never fire a burst of catch-up cycles.

### 4.4 Shutdown

On `SIGINT` or `SIGTERM`: finish the current cycle, print a one-line summary (cycles, failed
pushes, overruns) to stderr, unlink the segment and exit 0. A crash leaves the segment behind;
the next producer recovers it (stale-segment handling in `shm.hpp`).

### 4.5 Test hooks

`--inject-overrun-every N` busy-waits past the deadline every N cycles, so the overrun path
can be tested without a noisy machine. Off by default.

## 5. Monitor

Not real-time. Runs at normal priority.

### 5.1 Attach

Open the segment as consumer. If it does not exist yet, retry every 100 ms until
`--attach-timeout-s` (default 10), then exit with code 3.

### 5.2 Drain loop

Every 1 ms: pop every available message, then check the heartbeat. For each message:

- **CRC:** a mismatch counts as a corrupt message and is excluded from statistics.
- **Sequence:** if `seq != last_seq + 1`, add `seq - last_seq - 1` to lost cycles.
- **Overrun:** count messages with `kFlagOverrun`.
- **Jitter:** `t_wake - t_sched`, recorded in a histogram.
- **Latency:** `t_recv - t_send`, where `t_recv` is read by the monitor at pop time, recorded
  in a histogram.

### 5.3 Producer health

| State | Condition | Action |
| --- | --- | --- |
| Alive | Heartbeat advanced within the timeout | None |
| Dead | Heartbeat unchanged for `--dead-after-ms` (default 50, five periods) | Log `producer dead` with timestamp, once |
| Recovered | While dead, `refresh_if_replaced()` returns true and the new heartbeat advances | Log `producer recovered`, reset `last_seq` |

While dead, call `refresh_if_replaced()` every 100 ms.

### 5.4 Output

- `--csv PATH`: one row per message: `seq,t_sched_ns,t_wake_ns,t_send_ns,t_recv_ns,flags,crc_ok`.
- On exit, a summary to stdout: messages, lost cycles, overruns, corrupt messages, dead
  events, and p50, p99, p99.9 and max of jitter and latency in µs.
- `--duration-s` to stop on its own; also stops on `SIGINT` or `SIGTERM`.

## 6. Failure modes

Each row has an integration test that runs the real binaries.

| Failure | Detected by | Expected behavior |
| --- | --- | --- |
| Producer crashes (`SIGKILL`) | Heartbeat stops | Monitor logs `producer dead` within `dead-after-ms` + 1 ms; restart the producer and it logs `producer recovered` |
| Monitor falls behind, ring fills (`SIGSTOP` monitor) | Sequence gap after resume, heartbeat kept advancing | Producer never blocks; monitor counts lost cycles equal to the producer's failed pushes; no `producer dead` |
| Producer overruns its period | `kFlagOverrun` and a `seq` jump | Monitor counts the overrun and the skipped cycles as lost |
| Stale segment left after a crash | Bad magic or version, or dead producer pid | The next producer recreates the segment; a second live producer exits with code 2 |

## 7. Measurement

- **Hardware:** Raspberry Pi 4 or 5 running 64-bit Linux. Not a Mac and not a CI runner.
- **Kernel:** PREEMPT_RT for the published numbers; a stock kernel run is kept as a baseline.
- **Noisy neighbor:** `stress-ng --cpu N --io 2 --vm 1` on every core.
- **Configurations:**
  1. No isolation: producer `SCHED_FIFO`, unpinned.
  2. cgroup v2 limits: stress-ng in a cgroup with `cpu.max` limited, producer outside it.
  3. Dedicated core: `isolcpus=3 nohz_full=3 rcu_nocbs=3`, producer pinned to CPU 3, IRQs steered off it.
- **Run:** 10 minutes per configuration (60,000 cycles), 3 repetitions; report the worst repetition.
- **Recorded:** `results/environment.txt` (model, kernel `uname -a`, cmdline, governor, compiler,
  commit hash) next to each CSV.
- **Published:** README table of p50, p99, p99.9, max jitter and lost cycles per configuration,
  plus `results/jitter.png`.

## 8. Open questions

- Pi 4 or Pi 5? This decides the core count, the stress-ng arguments and the isolated CPU.
- Is a 50 ms dead timeout right, or should it be tighter for the safety-island story later?
- Should the producer unlink the segment on clean exit (current spec), or leave it for the
  monitor to see a final state?
