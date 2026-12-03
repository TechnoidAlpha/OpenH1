#!/usr/bin/env python3
"""Each kernel's GPU time over a run, from debug.kernel_times' log lines.

The Vulkan backend with HALO_KERNEL_TIMES=N (debug.kernel_times) logs, every 30
timed frames, a summary and a line for each unit of GPU work
(port/linux/vulkan/xgpu_vulkan_kernel_times.c):

  vulkan: kernel times: frames F to L (N timed), timed T ms a frame, span S ms,
    between submissions G ms, measured M ms (P% timed), K timestamps a frame
  vulkan: kernel time: X ms, C a frame, LABEL

This reads one run's log (halo.log) and prints each label's p50 and mean
milliseconds a frame over the run's summaries (each the mean of its 30 timed
frames; a label missing from a summary ran 0 ms in it), the largest first, with
the totals; or, given 2 to 4 logs, each label's p50 in each run side by side,
with the difference from the first run.

  python tools/kernel_times.py halo.log
  python tools/kernel_times.py --from 600 before.log after.log
  python tools/kernel_times.py --group a.log b.log c.log

--from F leaves out the summaries that begin before frame F (the map's
loading, the first frames' pipelines). --group sums the labels by what owns
them: the setting's name in capitals that begins a label ("LIGHT
TRANSPORT", "DLSS RR", "AS"), "game" for the game's own passes.
"""

import argparse
import re
import statistics
import sys

SUMMARY = re.compile(
    r"vulkan: kernel times: frames (\d+) to (\d+) \((\d+) timed\), timed ([\d.]+) ms a frame, "
    r"span ([\d.]+) ms, between submissions ([\d.]+) ms, measured (?:([\d.]+) ms \(([\d.]+)% timed\)|none), "
    r"([\d.]+) timestamps a frame"
)
KERNEL = re.compile(r"vulkan: kernel time: ([\d.]+) ms, ([\d.]+) a frame, (.+?)\s*$")

# the totals' rows, after the labels'
TOTALS = ("timed", "span", "between submissions", "measured")


class Summary:
    def __init__(self, match):
        self.first = int(match.group(1))
        self.last = int(match.group(2))
        self.frames = int(match.group(3))
        self.totals = {
            "timed": float(match.group(4)),
            "span": float(match.group(5)),
            "between submissions": float(match.group(6)),
        }
        if match.group(7) is not None:
            self.totals["measured"] = float(match.group(7))
        self.timestamps = float(match.group(9))
        # label: (milliseconds a frame, pieces a frame)
        self.kernels = {}


def read_log(path):
    """The log's summaries, each with its kernels' lines (those after it)."""
    summaries = []
    with open(path, encoding="utf-8", errors="replace") as log:
        for line in log:
            match = SUMMARY.search(line)
            if match:
                summaries.append(Summary(match))
                continue
            match = KERNEL.search(line)
            if match and summaries:
                label = match.group(3)
                milliseconds, pieces = summaries[-1].kernels.get(label, (0.0, 0.0))
                summaries[-1].kernels[label] = (milliseconds + float(match.group(1)), pieces + float(match.group(2)))
    return summaries


def owner_of(label):
    """The setting that owns a label: its leading words in capitals; "game" for
    the game's own work; else the label itself (a kernel's source, the early
    commands)."""
    words = label.split()
    owned = []
    for word in words:
        if re.fullmatch(r"[A-Z0-9][A-Z0-9-]*", word):
            owned.append(word)
        else:
            break
    if owned:
        return " ".join(owned)
    if words and words[0] == "game":
        return "game"
    return label


def grouped(summaries):
    for summary in summaries:
        kernels = {}
        for label, (milliseconds, pieces) in summary.kernels.items():
            owner = owner_of(label)
            had = kernels.get(owner, (0.0, 0.0))
            kernels[owner] = (had[0] + milliseconds, had[1] + pieces)
        summary.kernels = kernels
    return summaries


class Run:
    """A run's labels' p50 and mean milliseconds and mean pieces a frame over
    its summaries, and its totals'."""

    def __init__(self, path, summaries):
        self.path = path
        self.summaries = summaries
        labels = sorted({label for summary in summaries for label in summary.kernels})
        self.p50 = {}
        self.mean = {}
        self.pieces = {}
        for label in labels:
            values = [summary.kernels.get(label, (0.0, 0.0)) for summary in summaries]
            times = [value[0] for value in values]
            self.p50[label] = statistics.median(times)
            self.mean[label] = statistics.fmean(times)
            self.pieces[label] = statistics.fmean(value[1] for value in values)
        self.totals_p50 = {}
        self.totals_mean = {}
        for total in TOTALS:
            values = [summary.totals[total] for summary in summaries if total in summary.totals]
            if values:
                self.totals_p50[total] = statistics.median(values)
                self.totals_mean[total] = statistics.fmean(values)

    def describe(self):
        if not self.summaries:
            return f"{self.path}: no kernel times (HALO_KERNEL_TIMES unset, or every summary before --from)"
        frames = sum(summary.frames for summary in self.summaries)
        return (f"{self.path}: {len(self.summaries)} summaries, frames {self.summaries[0].first} to "
                f"{self.summaries[-1].last}, {frames} timed")


def single_table(run, top):
    lines = [run.describe()]
    if not run.summaries:
        return lines
    labels = sorted(run.p50, key=lambda label: (-run.p50[label], -run.mean[label], label))
    if top:
        labels = labels[:top]
    width = max([len(label) for label in labels] + [len(total) for total in TOTALS] + [6])
    lines.append(f"  {'kernel':<{width}}  {'p50 ms':>8}  {'mean ms':>8}  {'a frame':>8}")
    for label in labels:
        lines.append(f"  {label:<{width}}  {run.p50[label]:8.3f}  {run.mean[label]:8.3f}  {run.pieces[label]:8.2f}")
    lines.append("")
    for total in TOTALS:
        if total in run.totals_p50:
            lines.append(f"  {total:<{width}}  {run.totals_p50[total]:8.3f}  {run.totals_mean[total]:8.3f}")
    measured = [summary for summary in run.summaries if "measured" in summary.totals]
    if measured:
        timed = statistics.fmean(summary.totals["timed"] for summary in measured)
        whole = statistics.fmean(summary.totals["measured"] for summary in measured)
        if whole > 0.0:
            lines.append(f"  (the labels sum to {100.0 * timed / whole:.1f}% of the measured GPU time, over the "
                         f"{len(measured)} summaries that have it)")
    return lines


def side_by_side(runs, top, use_mean):
    lines = [f"run {index + 1}: {run.describe()}" for index, run in enumerate(runs)]
    pick = (lambda run: run.mean) if use_mean else (lambda run: run.p50)
    labels = sorted({label for run in runs for label in pick(run)},
                    key=lambda label: (-max(pick(run).get(label, 0.0) for run in runs), label))
    if top:
        labels = labels[:top]
    width = max([len(label) for label in labels] + [len(total) for total in TOTALS] + [6])
    names = [f"run {index + 1}" for index in range(len(runs))]
    what = "mean" if use_mean else "p50"
    header = f"  {'kernel (' + what + ' ms)':<{width}}"
    for index, name in enumerate(names):
        header += f"  {name:>9}" + (f"  {'diff':>8}" if index else "")
    lines.append("")
    lines.append(header)

    def row(name, values):
        text = f"  {name:<{width}}"
        for index, value in enumerate(values):
            text += f"  {value:9.3f}" if value is not None else f"  {'-':>9}"
            if index:
                if value is not None and values[0] is not None:
                    text += f"  {value - values[0]:+8.3f}"
                else:
                    text += f"  {'':>8}"
        return text

    for label in labels:
        lines.append(row(label, [pick(run).get(label, 0.0) if run.summaries else None for run in runs]))
    lines.append("")
    totals = (lambda run: run.totals_mean) if use_mean else (lambda run: run.totals_p50)
    for total in TOTALS:
        if any(total in totals(run) for run in runs):
            lines.append(row(total, [totals(run).get(total) for run in runs]))
    return lines


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("logs", nargs="+", help="a run's halo.log (2 to 4: side by side)")
    parser.add_argument("--from", dest="start", type=int, default=0,
                        help="leave out the summaries that begin before this frame")
    parser.add_argument("--group", action="store_true", help="sum the labels by the setting that owns them")
    parser.add_argument("--top", type=int, default=0, help="only the largest this many labels")
    parser.add_argument("--mean", action="store_true", help="side by side: the means, not the p50s")
    arguments = parser.parse_args(argv)
    if len(arguments.logs) > 4:
        parser.error("at most 4 runs side by side")
    runs = []
    for path in arguments.logs:
        summaries = [summary for summary in read_log(path) if summary.first >= arguments.start]
        if arguments.group:
            summaries = grouped(summaries)
        runs.append(Run(path, summaries))
    if len(runs) == 1:
        lines = single_table(runs[0], arguments.top)
    else:
        lines = side_by_side(runs, arguments.top, arguments.mean)
    print("\n".join(lines))
    return 0 if all(run.summaries for run in runs) else 1


if __name__ == "__main__":
    sys.exit(main())
