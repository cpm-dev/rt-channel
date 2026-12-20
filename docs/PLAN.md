# rt-channel plan

Implements [SPEC.md](SPEC.md). Each task names its owner, what it depends on, and when it is
done. Update the checkbox in the same PR that finishes the task.

## How we work

1. **Spec first.** A change in behavior starts as a SPEC.md edit in its own small PR, or as
   the first commit of the feature PR. Code that does something the spec doesn't say is a review
   finding.
2. **One task, one branch, one PR.** Name branches `<task-id>-<short-name>`, e.g.
   `p2-producer-loop`. Put the task ID in the PR title: `[P2] Producer loop`.
3. **Done means:** acceptance criteria met, tests for it in CI, CI green on all 7 jobs, PLAN.md
   checkbox ticked, SPEC.md still true.
4. **Owners.**
   - **You** write the real-time core and the detection logic. That is the part to be able to
     explain line by line, so it's yours to write. I review it.
   - **Claude** writes the scaffolding around it: build, CI, test harnesses, scripts, plots and
     docs. You review it and you merge.
   - **Both:** you decide, I draft or do the legwork.
5. **Merging.** I push branches and open PRs. You merge.

## M0: Housekeeping

- [ ] **H1** Make `producer` and `monitor` Linux-only in CMake and CI, so the macOS job keeps
  building the library and unit tests. *Owner: Claude.* Done when macOS CI stays green with
  `src/` present.
- [ ] **H2** README: relabel the Mac microbenchmark row as a ring benchmark, separate from the
  jitter table. Decide whether `scripts/test_cpp_jitter.py` stays as a local tool or goes.
  *Owner: Claude drafts, you decide.*
- [ ] **H3** Delete the merged branches (`bug-fix/git-ignore-shm-int`, `cpm-dev-patch-1`,
  `cpm-dev-patch-2`). Decide on `claude/nifty-gauss-0uecv2` (architecture diagram): update its
  field names to match `Message` and merge it, or drop it. *Owner: You.*
- [ ] **H4** Answer the open questions in SPEC.md section 8. *Owner: You.*

## M1: Producer

- [ ] **P1** `message_crc(const Message&)` over the fields, as SPEC 3 defines, plus unit tests
  (a known vector, every field flips the CRC, padding never affects it). *Owner: Claude.*
  *Depends on:* nothing.
- [ ] **P2** Producer loop: absolute-time release, fill and push, heartbeat every cycle, overrun
  detection and skip (SPEC 4.2, 4.3). *Owner: You.* *Depends on:* P1, H1.
  Done when a 10 s run on Linux with no monitor gives `seq` advancing by 1 per cycle,
  `heartbeat == cycles`, and failed pushes beginning once the ring fills at cycle 256.
- [ ] **P3** Startup and shutdown: options, `mlockall`, `SCHED_FIFO` with fallback, CPU pin,
  pre-fault, signals, summary, unlink (SPEC 4.1, 4.4). *Owner: You.* *Depends on:* P2.
- [ ] **P4** `--inject-overrun-every N` (SPEC 4.5). *Owner: You.* *Depends on:* P2.

## M2: Monitor

- [ ] **M1** Attach with retry, drain loop, CRC, sequence-gap and overrun counting (SPEC 5.1,
  5.2). *Owner: You.* *Depends on:* P1.
- [ ] **M2** Producer health state machine: dead after timeout, reattach with
  `refresh_if_replaced()`, recovered (SPEC 5.3). *Owner: You.* *Depends on:* M1.
- [ ] **M3** Histograms and percentiles for jitter and latency, CSV writer, exit summary
  (SPEC 5.4). *Owner: Claude.* *Depends on:* M1's interfaces, agreed in M1's PR.

## M3: Failure-mode tests

- [ ] **F1** Integration test harness: starts the real `producer` and `monitor` with a unique
  segment name, sends signals, parses the monitor's output. Runs in CI on Linux.
  *Owner: Claude.* *Depends on:* P3, M2.
- [ ] **F2** One test per row of SPEC 6: kill the producer, stop the monitor, inject an
  overrun, leave a stale segment and start a second producer. *Owner: Claude writes them; you
  review them against the spec.* *Depends on:* F1, P4.
- [ ] **F3** Fill in the README failure-mode table from the passing tests. *Owner: Claude.*

## M4: Measurement on the Pi

- [ ] **E1** Pi setup: 64-bit OS, PREEMPT_RT kernel, `isolcpus` on the kernel command line,
  stress-ng and build tools installed. *Owner: You* (it's your hardware); Claude writes the
  steps as `docs/pi-setup.md`.
- [ ] **E2** `scripts/run_experiment.sh`: the three configurations, cgroup setup, CPU pinning,
  IRQ steering, `environment.txt` capture, refusing to run if `SCHED_FIFO` failed.
  *Owner: Claude.* *Depends on:* P3, M3.
- [ ] **E3** `scripts/plot_latency.py`: jitter distribution per configuration to
  `results/jitter.png`, plus the README table rows. *Owner: Claude.* *Depends on:* M3.
- [ ] **E4** Run it: stock kernel baseline, then PREEMPT_RT, 3 repetitions each.
  *Owner: You* (on the Pi). *Depends on:* E1 to E3.

## M5: Write-up

- [ ] **W1** README: results table and plot, failure-mode table, remove the "not collected yet"
  text. *Owner: Both.* Claude drafts from the data; you write the analysis, the part where you
  explain why the numbers look the way they do.

## Order

```
H1 ─┬─ P1 ─┬─ P2 ── P3 ─┬─ P4 ──────┐
    │      │            │           ├── F1 ── F2 ── F3 ──┐
    │      └─ M1 ── M2 ─┴───────────┘                    ├── W1
    │             └── M3 ── E2, E3 ── E4 (needs E1) ─────┘
H2, H3, H4 any time
```

Next up: **H1** and **P1** (Claude, small), then **P2** (you).
