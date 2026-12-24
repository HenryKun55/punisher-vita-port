#!/bin/bash
# The junkyard's part 2 (Chop2) with no human input, in Vita3K (tools/qa_vita3k.sh, the QA copy
# build-vita3k-qa): the QA autoplay file (tools/qa/chop2_autoplay.sh, shim/src/qa_level.c) takes the
# game from the profile screen to Chop2 and keeps it there PLAY_SECONDS, the log recording the
# frame times; the screenshots are named as the script's shots. Vita3K does not reproduce the
# console's render cost (docs/VITA_PERF.md): this run checks the path and counts the draws a
# frame; the numbers that matter come from the console run (the same file, docs/VITA_CHOP2.md).
# usage: [PLAY_SECONDS=60] [MHZ=444] [CORES=n] tools/qa/vita_chop2.sh [out dir]
set -u
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
OUT=${1:-$ROOT/build-vita/qa_chop2}
rm -rf "$OUT"; mkdir -p "$OUT"
QA_FILE=$OUT/qa_autoplay.txt
PLAY_SECONDS=${PLAY_SECONDS:-60} SHOTS=1 "$ROOT/tools/qa/chop2_autoplay.sh" "$QA_FILE" || exit 1
B=${BUILD:-$ROOT/build-vita}
for f in eboot.bin punisher.vpk; do
    if [ ! "$B/$f" -nt "$B/punisher.velf" ]; then
        echo "vita_chop2: $B/$f is not newer than punisher.velf: the package is stale; rebuild" >&2
        exit 1
    fi
done
# One game run at a time on this machine.
until mkdir /tmp/pun-vita3k.lock 2>/dev/null; do echo "vita_chop2: another run holds /tmp/pun-vita3k.lock; waiting"; sleep 20; done
trap 'rmdir /tmp/pun-vita3k.lock' EXIT
QA_FILE=$QA_FILE LAYOUT=ok TIMEOUT=${TIMEOUT:-1800} BUILD=$B "$ROOT/tools/qa_vita3k.sh" "0:mark=boot" "$OUT" > "$OUT/qa_vita3k.txt" 2>&1
tail -3 "$OUT/qa_vita3k.txt"
L=$OUT/punisher.log
echo "--- level loads and the autoplay's waits"
grep -a "level load:\|qa autoplay\|\[input\] wait\|\[input\] deadline" "$L" | cut -c1-160
echo "--- frame times of the Chop2 segment (the mark chop2 to end)"
grep -a "frametime segment chop2\|frametime 10s" "$L" | cut -c1-260
echo "--- draws a frame"
grep -a "GL draws and" "$L" | cut -c1-200 | tail -12
echo "--- problems"
grep -a -c "invalid read\|FATAL\|MALLOC FAILED" "$L"
