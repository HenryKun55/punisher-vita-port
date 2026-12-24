#!/usr/bin/env python3
"""One row per mission log (punisher.log of a vita_bench run): did it get into play, the memory peaks
(newlib in use, system main memory low, vitaGL free pools), MALLOC FAILED and warnings.
usage: stability_log.py <label> <mission> <punisher.log>  |  --header"""
import re, sys

if sys.argv[1] == "--header":
    print("%-8s %-8s %7s %7s %8s %8s %8s %6s %s" % ("run", "result", "newlibK", "mainLow", "cdramMin", "ramMin", "fps_p10", "malloc", "notes"))
    sys.exit(0)
label, mission, path = sys.argv[1:4]
text = open(path, errors="replace").read().splitlines()
peak = low_main = 0
low_main = 1 << 40
cd = ram = 1 << 40
fps = []
malloc = 0
notes = {}
play = False
for l in text:
    if "MALLOC FAILED" in l:
        malloc += 1
    m = re.search(r"newlib (\d+) KiB in use \(peak (\d+)\).*main (\d+) KiB \(low (\d+)\)", l)
    if m:
        peak = max(peak, int(m.group(2)))
        low_main = min(low_main, int(m.group(4)))
    m = re.search(r"perf: vitaGL free: cdram (\d+) KiB, ram (\d+) KiB", l)
    if m:
        cd = min(cd, int(m.group(1)))
        ram = min(ram, int(m.group(2)))
    m = re.search(r"perf: ([\d.]+) fps", l)
    if m:
        play = True
        fps.append(float(m.group(1)))
    for key in ("invalid read", "invalid write", "failed", "crash", "exception", "unhandled", "no memory", "out of memory", "stack overflow"):
        if key in l.lower() and "MALLOC FAILED" not in l:
            notes[key] = notes.get(key, 0) + 1
i = next((k for k, v in enumerate(fps) if v >= 25), len(fps))   # (the loading screens run at 0-10 fps)
fps_play = fps[i:]
res = "play" if play and fps_play else "NO-PLAY"
if text and ("fatal" in text[-1].lower() or "crash" in text[-1].lower()):
    res = "CRASH"
print("%-8s %-8s %7d %7d %8s %8s %8s %6d %s" % (
    "%s_m%s" % (label, mission), res, peak, low_main if low_main < 1 << 40 else 0,
    cd if cd < 1 << 40 else "-", ram if ram < 1 << 40 else "-", "%.1f" % (sorted(fps_play)[len(fps_play) // 10] if fps_play else 0),
    malloc, ", ".join("%s x%d" % kv for kv in notes.items())))
