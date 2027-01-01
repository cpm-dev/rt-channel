# rt-channel

A lock-free channel in shared memory between two Linux processes, carrying messages from a
1 ms periodic real-time task, with a health monitor that detects missed deadlines and a dead
producer. Measured under a noisy neighbor with no isolation, cgroup v2 limits, and a dedicated core.


## Result

![wakeup jitter by configuration](results/jitter.png)

| Configuration | p50 jitter | p99 jitter | p99.9 jitter | Max jitter | Lost cycles |
| --- | --- | --- | --- | --- | --- |
| Ring hot-path benchmark (local Mac) | 0.041 µs | 0.042 µs | 0.124 µs | 37.917 µs | 0 |
| No isolation | — | — | — | — | — |
| cgroup v2 limits | — | — | — | — | — |
| Dedicated core | — | — | — | — | — |

The local Mac value is a ring push/pop microbenchmark of 100,000 measured iterations. It measures
execution-duration variance, not 1 ms task wakeup jitter or shared-memory process latency. The remaining
isolation configurations have not been collected yet.

Hardware, kernel and settings: see `results/environment.txt`.

## Architecture

```
 producer (SCHED_FIFO, 1 ms)                      monitor
 ┌──────────────────────────┐   shared memory    ┌──────────────────────────────┐
 │ clock_nanosleep(ABSTIME) │   ┌────────────┐   │ drain ring                    │
 │ stamp Message            │──▶│ SPSC ring  │──▶│ latency + jitter histograms   │
 │ try_push (never blocks)  │   │ heartbeat  │   │ sequence gaps, overruns       │
 └──────────────────────────┘   └────────────┘   │ heartbeat timeout → dead      │
                                                 └──────────────────────────────┘
```


## Failure modes

| Failure | Detected by | Behavior |
| --- | --- | --- |
| Producer crashes | | |
| Monitor falls behind, ring fills | | |
| Producer overruns its period | | |
| Stale segment left after a crash | | |



## Next steps

- Run inside a Yocto image with a PREEMPT_RT kernel.
- A Go supervisor that launches workloads from a manifest with per-criticality cgroup limits.
- A Zephyr safety island on a Raspberry Pi Pico that watches the heartbeat over UART and triggers recovery.
- The same channel across two KVM or Xen guests over shared memory (the virtio idea).

## Build and run

```bash
cmake -B build && cmake --build build -j && ctest --test-dir build --output-on-failure
cmake -B build-tsan -DSANITIZE=thread && cmake --build build-tsan -j && ctest --test-dir build-tsan
sudo scripts/run_experiment.sh 60 3
python3 scripts/plot_latency.py
```

## Pre-commit checks

Requires `clang-format` and `clang-tidy`:

```bash
scripts/pre_commit.sh format   # apply clang-format
scripts/pre_commit.sh check    # verify formatting without modifying files
scripts/pre_commit.sh lint     # build test targets and run clang-tidy
scripts/pre_commit.sh all      # formatting, build, clang-tidy, and tests
```

CI runs the same format and static-analysis checks on pull requests.


## Linux checks in Docker

Runs the CI checks on Linux from any machine with Docker, on the working tree as it is. On macOS
this is the only local way to compile the Linux-only `producer`:

```bash
scripts/docker_check.sh             # every check: release, sanitizers, lint
scripts/docker_check.sh release     # one check: release, address, undefined, thread or lint
scripts/docker_check.sh producer --cpu -1 --duration-s 2 --inject-overrun-every 100
```

`producer` is for checking behavior only; jitter measured in a container or VM is not a result. If
`SCHED_FIFO` fails with "Operation not permitted", the host kernel gives containers no real-time
budget (`CONFIG_RT_GROUP_SCHED`), and the producer correctly refuses to run.

## Opening a pull request

Requires an authenticated `gh` (`gh auth login`). From a feature branch with a clean tree:

```bash
scripts/open_pr.sh                      # clean build + ctest + TSan, push, open PR in $EDITOR
scripts/open_pr.sh -t "Add producer" --draft
scripts/open_pr.sh --skip-checks --no-edit
```

The body comes from `.github/pull_request_template.md`, with the branch's commits and diffstat appended.
