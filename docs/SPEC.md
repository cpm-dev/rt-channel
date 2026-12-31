# rt-channel specification

Status: draft v5 (v4 plus monitor clarifications in 5.2, 5.3 and 6). This file is the source of truth for behavior. When code and spec disagree,
either the code is wrong or the spec changes first, in its own PR.

## 1. Purpose

Move fixed-size messages from a 1 ms periodic real-time task to a monitor process through a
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
| Producer | `src/producer.cpp` | Done |
| Monitor | `src/monitor.cpp` | Done |
| Experiment + plots | `scripts/run_experiment.sh`, `scripts/plot_latency.py` | Written; not run on the Pi yet |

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
| `flags` | `kFlagOverrun` if this cycle woke at or after the next release (see 4.3) |
| `crc` | CRC-8 (SAE J1850) over the raw bytes `[0, offsetof(Message, crc))`: `seq` through `flags`, 33 bytes in host byte order. Those bytes contain no padding; `static_assert(offsetof(Message, crc) == 33)` keeps it that way |
| `reserved` | Zero |

Segment: `ShmHeader` (magic, version, producer pid, instance id), a `heartbeat` counter and the
ring. Ring capacity: 1024 messages (1.024 s of history at 1 ms). Both processes open the
same type, `rtchan::Channel` (`kRingCapacity`), defined once in `include/rtchan/channel.hpp`.

The CRC uses host byte order because both processes run on one machine. It catches torn or
corrupted messages, not a cross-machine format; a cross-machine transport would need a fixed byte order.

## 4. Producer

### 4.1 Startup

1. Parse command-line options:

   | Option | Default | Meaning |
   | --- | --- | --- |
   | `--name` | `/rtchan_spsc` | Segment name |
   | `--period-us` | `1000` | Period in microseconds |
   | `--priority` | `80` | `SCHED_FIFO` priority, 1 to 99 |
   | `--cpu` | `3` | CPU to pin to; `-1` disables pinning |
   | `--duration-s` | `0` | Run time; `0` runs until signalled |
   | `--inject-overrun-every` | `0` | Test hook (4.5); `0` is off |

   An invalid value prints usage and exits with code 64.
2. Real-time setup: `mlockall(MCL_CURRENT | MCL_FUTURE)`, pin to `--cpu` (skipped for `-1`),
   and `SCHED_FIFO` at `--priority`. Attempt every step even if an earlier one fails, print an
   error for each failure, and if any failed, **exit with code 3 without creating the segment**.
   The producer never runs without full real-time setup: a degraded run produces numbers that
   look valid and aren't. Privileges come from the environment, not from a flag: run as root,
   or grant the binary `cap_sys_nice,cap_ipc_lock`.
3. Open the segment as producer. If another live producer owns it, exit with code 2.
   `MCL_FUTURE` locks the segment as it is mapped.
4. Pre-fault the stack (touch 64 KiB of it) before the first release. `mlockall` already
   faulted in and locked every mapped page; the stack is the one region still to grow.

### 4.2 Loop

Release times are absolute: `t_sched(n) = t_start + n * period`. Each cycle:

1. `clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, t_sched)`.
2. Read `t_wake`. Fill the message and compute the CRC. Read `t_send` and `try_push`.
3. Increment `heartbeat` (release), **whether or not the push succeeded**. A full ring means
   the monitor is behind, not that the producer is dead; the heartbeat keeps those apart.
4. Count failed pushes locally. Never block, retry, allocate, log or make a syscall other than
   the clock calls in the loop.

### 4.3 Overrun

A cycle overruns when it wakes at or after the next release: `t_wake >= t_sched + period`.
Then `missed = (t_wake - t_sched) / period` releases (at least 1) have already passed.

1. **The message describes the release it actually served.** Its `seq` and `t_sched` are
   those of the late release, unchanged, with `kFlagOverrun` set. Jitter (`t_wake - t_sched`)
   is therefore the true lateness, one period or more. Never move `t_sched` forward before
   stamping: that would cap recorded jitter below one period and hide every missed deadline
   from the histogram.
2. **Then skip what has passed.** Advance `seq` and `t_sched` by `missed + 1` instead of 1.
   The next message's `seq` jumps by `missed`, which the monitor counts as lost cycles, and
   the next sleep targets the first release still in the future.
3. Never sleep for a negative time and never fire a burst of catch-up cycles.

Example, period 1 ms: release `seq` 10 is due at t = 10 ms and the producer wakes at 12.5 ms.
`missed` = 2. Message `seq` 10 has `t_sched` = 10 ms, jitter 2.5 ms and `kFlagOverrun` set.
Releases 11 and 12 (due at 11 and 12 ms) are skipped. The next message is `seq` 13, due at
13 ms, so the monitor sees a gap of 2.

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

Every 1 ms (one producer period; the ring holds about 1 s, so a late poll loses nothing): pop every available message, then check the heartbeat. For each message:

- **CRC:** a mismatch counts as a corrupt message and is excluded from statistics. Its `seq`
  can't be trusted either, so the next good message shows a gap: a corrupt cycle also counts as lost.
- **Sequence:** if `seq != last_seq + 1`, add `seq - last_seq - 1` to lost cycles.
- **Overrun:** count messages with `kFlagOverrun`.
- **Jitter:** `t_wake - t_sched`, recorded in a histogram.
- **Latency:** `t_recv - t_send`, where `t_recv` is read by the monitor at pop time, recorded
  in a histogram. Messages already waiting when the monitor attaches are included, so the
  maximum can reflect attach time, not channel latency.

### 5.3 Producer health

| State | Condition | Action |
| --- | --- | --- |
| Alive | Heartbeat advanced within the timeout | None |
| Dead | Heartbeat unchanged for `--dead-after-ms` (default 50, i.e. 50 periods) | Log `producer dead` with timestamp, once |
| Recovered | While dead, the heartbeat advances again: in a new segment (`refresh_if_replaced()` returned true) or in the same one (the producer was only stalled) | Log `producer recovered`. Reset `last_seq` only when the segment changed |

While dead, call `refresh_if_replaced()` every 100 ms.

Read the clock before the heartbeat. In the other order, a monitor paused between the two reads
would pair an old heartbeat with a late time and report a live producer as dead.

### 5.4 Output

- `--csv PATH`: one row per message: `seq,t_sched_ns,t_wake_ns,t_send_ns,t_recv_ns,flags,crc_ok`.
- On exit, a summary to stdout: messages, lost cycles, overruns, corrupt messages, dead
  events, and p50, p99, p99.9 and max of jitter and latency in µs.
- `--duration-s` to stop on its own; also stops on `SIGINT` or `SIGTERM`.

## 6. Failure modes

Each row has an integration test that runs the real binaries.

| Failure | Detected by | Expected behavior |
| --- | --- | --- |
| Producer crashes (`SIGKILL`) | Heartbeat stops | Monitor logs `producer dead` within `dead-after-ms` + 2 ms, plus its own scheduling delay (up to one poll to see the last heartbeat, one to see the timeout); restart the producer and it logs `producer recovered` |
| Monitor falls behind, ring fills (`SIGSTOP` monitor) | Sequence gap after resume, heartbeat kept advancing | Producer never blocks; monitor counts lost cycles equal to the producer's failed pushes; no `producer dead` |
| Producer overruns its period | `kFlagOverrun`, jitter of one period or more, and a `seq` jump | Monitor counts the overrun, records its full lateness as jitter, and counts the skipped releases as lost cycles |
| Stale segment left after a crash | Bad magic or version, or dead producer pid | The next producer recreates the segment; a second live producer exits with code 2 |

A killed producer must be reaped before it is restarted. Until its parent does so the process is a
zombie, its pid still counts as alive, and the new producer exits with code 2. A supervisor that
waits for its children does this anyway.

## 7. Measurement

- **Hardware:** Raspberry Pi 4 or 5 running 64-bit Linux. Not a Mac and not a CI runner.
- **Kernel:** PREEMPT_RT for the published numbers; a stock kernel run is kept as a baseline.
- **Noisy neighbor:** `stress-ng --cpu N --io 2 --vm 1` on every core.
- **Configurations:**
  1. No isolation: producer `SCHED_FIFO`, unpinned.
  2. cgroup v2 limits: stress-ng in a cgroup with `cpu.max` limited, producer outside it.
  3. Dedicated core: `isolcpus=3 nohz_full=3 rcu_nocbs=3`, producer pinned to CPU 3, IRQs steered off it.
- **Run:** 10 minutes per configuration (600,000 cycles), 3 repetitions; report the worst repetition,
  the one with the highest maximum jitter. The whole table row comes from that one run.
- **Boots:** `isolcpus` changes where the scheduler puts everything, so configurations 1 and 2 are
  measured on a boot without it and 3 on a boot with it. The script refuses the wrong combination.
- **Recorded:** `results/environment-CONFIG.txt` (model, kernel `uname -a`, cmdline, governor, compiler,
  commit hash) next to each CSV.
- **Published:** README table of p50, p99, p99.9, max jitter and lost cycles per configuration,
  plus `results/jitter.png`.

## 8. Open questions

- Pi 4 or Pi 5? This decides the core count, the stress-ng arguments and the isolated CPU.
- Is a 50 ms (50-period) dead timeout right, or should it be tighter for the safety-island story later?
- Should the producer unlink the segment on clean exit (current spec), or leave it for the
  monitor to see a final state?
