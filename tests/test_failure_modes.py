#!/usr/bin/env python3
"""One test per row of SPEC 6, run against the real producer and monitor.

usage: test_failure_modes.py BUILD_DIR

Needs SCHED_FIFO and mlockall (root, or cap_sys_nice and cap_ipc_lock on the
producer). Without them the producer refuses to run, and this exits 77, which
ctest shows as skipped. Set RTCHAN_REQUIRE_RT=1 to make that a failure instead.
"""

import csv
import os
import re
import signal
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path

BUILD = Path(sys.argv.pop(1) if len(sys.argv) > 1 else "build").resolve()
PERIOD_NS = 1_000_000
DEAD_AFTER_MS = 50
# Shared CI machines can delay the monitor, which is not real-time.
SCHEDULING_SLACK_MS = 200


def wait_for(condition, what, timeout=5.0):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        value = condition()
        if value:
            return value
        time.sleep(0.005)
    raise AssertionError(f"timed out waiting for {what}")


class Process:
    """A child whose stdout and stderr go to files, so it can never block on a full pipe."""

    def __init__(self, directory, program, *args):
        self.out = Path(tempfile.mkstemp(dir=directory, suffix=f".{program}.out")[1])
        self.err = Path(tempfile.mkstemp(dir=directory, suffix=f".{program}.err")[1])
        with self.out.open("w") as out, self.err.open("w") as err:
            self.child = subprocess.Popen(
                [BUILD / program, *map(str, args)], stdout=out, stderr=err
            )

    def send(self, number):
        self.child.send_signal(number)

    def finish(self, number=signal.SIGTERM):
        """Stops the process and returns (exit code, stdout, stderr)."""
        if self.child.poll() is None:
            self.child.send_signal(number)
        code = self.child.wait(timeout=10)
        return code, self.out.read_text(), self.err.read_text()

    def event_ns(self, text):
        """Monotonic time of the first logged event starting with `text`, or None."""
        found = re.search(rf"^\[(\d+)\] {re.escape(text)}", self.err.read_text(), re.M)
        return int(found.group(1)) if found else None

    def kill(self):
        if self.child.poll() is None:
            self.child.kill()
            self.child.wait()


def number(text, label):
    found = re.search(rf"^{re.escape(label)}:\s+(\d+)$", text, re.M)
    if not found:
        raise AssertionError(f"no '{label}' in:\n{text}")
    return int(found.group(1))


class FailureModes(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)
        self.name = f"/rtchan_fm_{os.getpid()}_{self._testMethodName}"
        self.segment = Path("/dev/shm") / self.name[1:]
        self.addCleanup(self.segment.unlink, missing_ok=True)
        self.csv = Path(self.directory.name) / "messages.csv"

    def start(self, program, *args):
        process = Process(self.directory.name, program, "--name", self.name, *args)
        self.addCleanup(process.kill)
        return process

    def start_producer(self, *args):
        return self.start("producer", "--cpu", -1, *args)

    def start_monitor(self, *args):
        monitor = self.start(
            "monitor", "--dead-after-ms", DEAD_AFTER_MS, "--csv", self.csv, *args
        )
        wait_for(lambda: monitor.event_ns("attached"), "the monitor to attach")
        return monitor

    def rows(self):
        with self.csv.open() as file:
            return [{k: int(v) for k, v in row.items()} for row in csv.DictReader(file)]

    def test_crashed_producer_is_detected_and_its_restart_followed(self):
        producer = self.start_producer()
        monitor = self.start_monitor()
        time.sleep(0.3)

        killed_ns = time.monotonic_ns()
        producer.send(signal.SIGKILL)
        dead_ns = wait_for(lambda: monitor.event_ns("producer dead"), "producer dead")
        delay_ms = (dead_ns - killed_ns) / 1e6
        # The last heartbeat can be up to one period older than the kill.
        self.assertGreaterEqual(delay_ms, DEAD_AFTER_MS - 2)
        self.assertLessEqual(delay_ms, DEAD_AFTER_MS + 2 + SCHEDULING_SLACK_MS)

        # Reap it, as a supervisor would: until then the pid is a zombie, which still counts as
        # a live owner, and the restart would exit with code 2.
        producer.child.wait()
        restarted = self.start_producer()
        wait_for(lambda: monitor.event_ns("producer recovered"), "producer recovered")
        time.sleep(0.3)
        code, out, err = monitor.finish()
        restarted.finish()

        self.assertEqual(code, 0, err)
        self.assertEqual(number(out, "dead events"), 1)
        rows = self.rows()
        restarts = [i for i in range(1, len(rows)) if rows[i]["seq"] < rows[i - 1]["seq"]]
        self.assertEqual(len(restarts), 1, "expected exactly one sequence restart")
        # Downtime is not lost cycles: only gaps within one producer's life count.
        gaps = sum(
            max(0, b["seq"] - a["seq"] - 1) for a, b in zip(rows, rows[1:], strict=False)
        )
        self.assertEqual(number(out, "lost"), gaps)

    def test_paused_monitor_never_blocks_or_condemns_the_producer(self):
        producer = self.start_producer()
        monitor = self.start_monitor()
        time.sleep(0.2)

        monitor.send(signal.SIGSTOP)
        time.sleep(2.0)  # the ring holds 1.024 s
        monitor.send(signal.SIGCONT)
        time.sleep(0.5)

        # Stop the producer first, so the monitor drains everything it sent.
        code, produced, err = producer.finish()
        self.assertEqual(code, 0, err)
        self.assertIsNone(monitor.event_ns("producer dead"), "a paused monitor is not a dead producer")
        time.sleep(0.02)
        code, out, err = monitor.finish()
        self.assertEqual(code, 0, err)

        sent, dropped, overruns = (number(produced, k) for k in ("Sent", "Dropped", "Overruns"))
        self.assertGreater(dropped, 500, "the ring should have overflowed")
        rows = self.rows()
        self.assertEqual(number(out, "messages"), sent)
        self.assertEqual(rows[0]["seq"], 0)

        # Never blocked: the producer kept its schedule across the whole pause.
        cycles = sent + dropped + overruns
        elapsed = (rows[-1]["t_wake_ns"] - rows[0]["t_sched_ns"]) // PERIOD_NS + 1
        self.assertAlmostEqual(cycles, elapsed, delta=2)

        # Every cycle the producer dropped or skipped shows up as lost. Releases skipped after
        # the very last message leave no gap to see.
        unseen = (rows[-1]["t_wake_ns"] - rows[-1]["t_sched_ns"]) // PERIOD_NS
        self.assertEqual(number(out, "lost"), dropped + overruns - unseen)

    def test_overrun_is_flagged_with_its_full_lateness(self):
        producer = self.start_producer("--inject-overrun-every", 100)
        monitor = self.start_monitor()
        time.sleep(1.0)
        code, produced, err = producer.finish()
        self.assertEqual(code, 0, err)
        time.sleep(0.02)
        code, out, err = monitor.finish()
        self.assertEqual(code, 0, err)

        late = [row for row in self.rows() if row["flags"] & 1]
        self.assertGreaterEqual(len(late), 9)
        self.assertEqual(number(out, "overruns"), len(late))
        for row in late:
            self.assertGreaterEqual(row["t_wake_ns"] - row["t_sched_ns"], PERIOD_NS)
        rows = self.rows()
        unseen = (rows[-1]["t_wake_ns"] - rows[-1]["t_sched_ns"]) // PERIOD_NS
        self.assertEqual(
            number(out, "lost"), number(produced, "Overruns") + number(produced, "Dropped") - unseen
        )

    def test_stale_segment_is_replaced_but_a_live_one_is_not(self):
        crashed = self.start_producer()
        wait_for(self.segment.exists, "the segment")
        time.sleep(0.05)
        crashed.send(signal.SIGKILL)
        crashed.child.wait()
        self.assertTrue(self.segment.exists(), "a crash must leave the segment behind")
        stale_inode = self.segment.stat().st_ino

        producer = self.start_producer()
        wait_for(
            lambda: self.segment.exists() and self.segment.stat().st_ino != stale_inode,
            "a new segment",
        )
        time.sleep(0.05)

        second = self.start_producer()
        self.assertEqual(second.child.wait(timeout=5), 2, second.err.read_text())
        self.assertIsNone(producer.child.poll(), "the first producer must keep running")
        producer.finish()
        self.assertFalse(self.segment.exists(), "a clean exit removes the segment")

    def test_garbage_segment_is_replaced(self):
        self.segment.write_bytes(b"\xff" * 4096)
        producer = self.start_producer()
        monitor = self.start_monitor()
        time.sleep(0.2)
        code, out, err = monitor.finish()
        self.assertEqual(code, 0, err)
        self.assertGreater(number(out, "messages"), 0)
        self.assertEqual(producer.finish()[0], 0)


def realtime_available():
    probe = subprocess.run(
        [BUILD / "producer", "--name", f"/rtchan_probe_{os.getpid()}", "--cpu", "-1", "--duration-s", "1"],
        capture_output=True,
        text=True,
        timeout=20,
    )
    if probe.returncode == 3:
        print(probe.stderr, end="", file=sys.stderr)
        return False
    probe.check_returncode()
    return True


if __name__ == "__main__":
    if not realtime_available():
        if os.environ.get("RTCHAN_REQUIRE_RT") == "1":
            sys.exit("FAIL: real-time setup is required here but not available")
        print("SKIP: the producer cannot get real-time scheduling here", file=sys.stderr)
        sys.exit(77)
    unittest.main(verbosity=2)
