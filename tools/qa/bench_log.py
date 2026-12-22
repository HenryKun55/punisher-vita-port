#!/usr/bin/env python3
"""Summary of a vita_mission.sh run's punisher.log, from mark=gameplay to mark=end:
game-thread / render / frame ms, GPU draws, GPU lateness and scenes per frame.
usage: bench_log.py <punisher.log> [label]   (prints one table row; --header prints the header)"""
import re, statistics, sys

HEAD = "%-10s %7s %7s %7s %7s %7s %7s %7s %7s %6s %6s" % (
    "run", "fps", "frame", "game", "draw", "swap", "rbusy", "p50", "p95", "draws", "gpudr")


def main():
    if sys.argv[1] == "--header":
        print(HEAD)
        return
    path, label = sys.argv[1], (sys.argv[2] if len(sys.argv) > 2 else "?")
    lines = open(path, errors="replace").read().splitlines()
    a = b = None
    for i, l in enumerate(lines):
        if "mark=gameplay" in l:
            a = i
        if "mark=end" in l and a is not None and b is None:
            b = i
    seg = lines[(a or 0):(b or len(lines))]
    perf, p50, p95, late, scenes = [], [], [], [], []
    rx = re.compile(r"perf: ([\d.]+) fps, frame ([\d.]+) ms = game ([\d.]+) \+ draw ([\d.]+) \+ swap ([\d.]+), (\d+) draws -> (\d+) gpu draws; render thread busy ([\d.]+)")
    fx = re.compile(r"frametime 10s .*?game \d+ frames avg [\d.]+ p50 ([\d.]+) p95 ([\d.]+)")
    for l in seg:
        m = rx.search(l)
        if m:
            perf.append(tuple(float(x) for x in m.groups()))
        m = fx.search(l)
        if m:
            p50.append(float(m.group(1))); p95.append(float(m.group(2)))
        m = re.search(r"GPU still on the frame before at (\d+) frame ends; ([\d.]+) scenes", l)
        if m:
            late.append(int(m.group(1))); scenes.append(float(m.group(2)))
    if not perf:
        print("%-10s no perf lines (overlay=1?)" % label)
        return
    # skip the first 3 samples (settling), median of the rest
    p = perf[3:] or perf
    med = lambda i: statistics.median(x[i] for x in p)
    print("%-10s %7.1f %7.1f %7.1f %7.1f %7.1f %7.1f %7.1f %7.1f %6.0f %6.0f   late=%s scenes=%s n=%d" % (
        label, med(0), med(1), med(2), med(3), med(4), med(7),
        statistics.median(p50) if p50 else 0, statistics.median(p95) if p95 else 0, med(5), med(6),
        sum(late) if late else "-", ("%.2f" % statistics.mean(scenes)) if scenes else "-", len(p)))


main()
