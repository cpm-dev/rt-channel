#!/usr/bin/env python3
"""Plot jitter per configuration and print the README table (SPEC 7).

usage: plot_latency.py [RESULTS_DIR]     (default: results/)

Reads CONFIG-N.csv written by run_experiment.sh, writes jitter.png next to them
and prints one table row per configuration. Each configuration is represented by
its worst repetition: the one with the highest maximum jitter.

Needs numpy and matplotlib.
"""

import sys
from pathlib import Path

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt
import numpy as np

# Fixed color per configuration, so a missing one never repaints the others.
CONFIGS = {
    "none": ("No isolation", "#257de0"),
    "cgroup": ("cgroup v2 limits", "#f47230"),
    "dedicated": ("Dedicated core", "#00b894"),
}
INK, MUTED, GRID = "#191919", "#666666", "#e6e6e6"
PERIOD_US = 1000


def load(path):
    """Returns (jitter in µs, lost cycles) for one run."""
    rows = np.loadtxt(path, delimiter=",", skiprows=1, dtype=np.int64, ndmin=2)
    rows = rows[rows[:, 6] == 1]  # a corrupt message has no trustworthy field
    if len(rows) == 0:
        sys.exit(f"{path}: no valid messages")
    jitter_us = (rows[:, 2] - rows[:, 1]) / 1000
    lost = int(np.sum(np.diff(rows[:, 0]) - 1))
    return jitter_us, lost


def worst_run(directory, config):
    paths = sorted(directory.glob(f"{config}-[0-9]*.csv"))
    runs = [load(path) for path in paths]
    return max(runs, key=lambda run: run[0].max(), default=None), len(runs)


def main():
    if len(sys.argv) > 2 or "-h" in sys.argv or "--help" in sys.argv:
        sys.exit(__doc__)
    default = Path(__file__).resolve().parent.parent / "results"
    directory = Path(sys.argv[1]) if len(sys.argv) == 2 else default

    figure, axes = plt.subplots(figsize=(9, 5), layout="constrained")
    table = []
    for config, (label, color) in CONFIGS.items():
        run, count = worst_run(directory, config)
        if run is None:
            print(f"no {config}-*.csv in {directory}", file=sys.stderr)
            table.append(f"| {label} | — | — | — | — | — |")
            continue
        jitter, lost = run
        # Nearest rank: always a value that was measured, like the monitor's summary.
        p50, p99, p999 = np.percentile(jitter, [50, 99, 99.9], method="inverted_cdf")
        table.append(
            f"| {label} | {p50:.1f} µs | {p99:.1f} µs | {p999:.1f} µs | {jitter.max():.1f} µs | {lost} |"
        )
        # Share of wakeups at least this late. A histogram would hide the rare late ones.
        x = np.sort(jitter)
        share = np.arange(len(x), 0, -1) / len(x)
        axes.step(x, share, where="pre", color=color, linewidth=2, label=label)
        axes.plot(x[-1], share[-1], "o", color=color, markersize=8, markeredgecolor="white")
        print(f"{config}: worst of {count} run(s), {len(x)} messages", file=sys.stderr)

    if not axes.lines:
        sys.exit("nothing to plot")

    axes.set_xscale("log")
    axes.set_yscale("log")
    axes.axvline(PERIOD_US, color=MUTED, linewidth=1, linestyle=(0, (4, 3)))
    axes.annotate(
        "deadline missed: 1 period", (PERIOD_US, 1), xytext=(-6, -4), textcoords="offset points",
        rotation=90, ha="right", va="top", color=MUTED, fontsize=9,
    )
    axes.set_title("Wakeup jitter under a noisy neighbor", loc="left", color=INK, fontsize=13)
    axes.set_xlabel("Jitter (µs), dot = worst wakeup", color=MUTED)
    axes.set_ylabel("Share of wakeups at least this late", color=MUTED)
    axes.grid(color=GRID, linewidth=0.8)
    axes.set_axisbelow(True)
    axes.tick_params(colors=MUTED, which="both")
    axes.spines[["top", "right"]].set_visible(False)
    axes.spines[["left", "bottom"]].set_color(GRID)
    axes.legend(frameon=False, labelcolor=INK, loc="lower left")
    figure.savefig(directory / "jitter.png", dpi=200)

    print("| Configuration | p50 jitter | p99 jitter | p99.9 jitter | Max jitter | Lost cycles |")
    print("| --- | --- | --- | --- | --- | --- |")
    print("\n".join(table))


if __name__ == "__main__":
    main()
