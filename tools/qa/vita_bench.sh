#!/bin/bash
# A fixed, repeatable run of vita_mission.sh per mission in Vita3K (444 MHz model, CORES=8) with
# overlay=1 (the perf: lines), the instruction profile kept (tools/qa/vita_prof.py), the log summarised
# (tools/qa/bench_log.py: ms per frame, game / draw / swap, render thread busy, GPU draws, p50/p95,
# GPU lateness). The game run is serialised with other agents by mkdir /tmp/pun-vita3k.lock.
# CORES=n: guest threads running at once (default 8; 3 = the Vita without the fourth core, with CFG_EXTRA=core3=0).
# usage: [BUILD=dir] [MHZ=444] [LABEL=x] tools/qa/vita_bench.sh <mission> [mission ...]
# out: build-vita3k-qa/bench/<LABEL>_m<N>/ (punisher.log, prof snapshots); table on stdout, appended to
#      build-vita3k-qa/bench/table_<LABEL>.txt
set -u
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
LABEL=${LABEL:-run}
MHZ=${MHZ:-444}
B=$ROOT/build-vita3k-qa/bench; mkdir -p "$B"
PY=${QA_PY:-$ROOT/.venv/bin/python}
# Watchdog: the game's log not written for 2 min (after it exists), or Vita3K's stdout past 1 GB (a game
# stuck in a loop of invalid reads writes tens of GB): kill our own Vita3K (the one on this tree's config)
# and truncate its stdout. Stops by itself when the run is over.
watchdog() {
    local glog="$ROOT/build-vita3k-qa/fs/ux0/data/punisher/punisher.log" vlog="${TMPDIR:-/tmp}/pun_qa_vita3k.log" now m
    sleep 60
    while kill -0 "$1" 2>/dev/null; do
        now=$(date +%s); m=$(stat -f %m "$glog" 2>/dev/null || echo "$now")
        if [ $((now - m)) -gt 120 ] || [ "$(stat -f %z "$vlog" 2>/dev/null || echo 0)" -gt 1000000000 ]; then
            echo "vita_bench: watchdog: log stopped or stdout too big, killing Vita3K"
            for p in $(ps -ax -o pid,command | grep "[V]ita3K.app" | grep "$ROOT/build-vita3k-qa" | awk '{print $1}' | head -1); do
                sample "$p" 3 -file "${STALL_OUT:-/tmp}/stall_sample_$$.txt" >/dev/null 2>&1
            done
            ps -ax -o pid,command | grep "[V]ita3K.app" | grep "$ROOT/build-vita3k-qa" | awk '{print $1}' | xargs kill -9 2>/dev/null
            sleep 2; : > "$vlog"
        fi
        sleep 10
    done
}
LOCK=/tmp/pun-vita3k.lock
"$PY" "$ROOT/tools/qa/bench_log.py" --header | tee -a "$B/table_$LABEL.txt"
for M in "$@"; do
    until mkdir "$LOCK" 2>/dev/null; do sleep 10; done
    trap 'rmdir "$LOCK" 2>/dev/null' EXIT INT TERM
    OUT=$B/${LABEL}_m$M; rm -rf "$OUT"; mkdir -p "$OUT"
    MHZ=$MHZ CORES=${CORES:-8} MENU_WAIT=${MENU_WAIT:-20000} TIMEOUT=${TIMEOUT:-1500} CFG="$(printf 'front_touch=0\nrear_touch=0\noverlay=1%s' "${CFG_EXTRA:+$'\n'$CFG_EXTRA}")" \
        nice -n 15 "$PY" "$ROOT/tools/qa/vita_prof.py" run "$OUT/prof" -- \
        bash "$ROOT/tools/qa/vita_mission.sh" "$M" "$OUT/qa" > "$OUT/run.txt" 2>&1 &
    MPID=$!
    watchdog $MPID >> "$OUT/run.txt" 2>&1 &
    wait $MPID
    cp "$ROOT/build-vita3k-qa/fs/ux0/data/punisher/punisher.log" "$OUT/" 2>/dev/null
    cp "$OUT/punisher.log" "$OUT/prof/" 2>/dev/null
    rmdir "$LOCK" 2>/dev/null; trap - EXIT INT TERM
    # Others queue for the same lock (they poll every 10 s): give them the turn before the next mission.
    [ "$M" != "${!#}" ] && sleep "${LOCK_GAP:-60}"
    "$PY" "$ROOT/tools/qa/bench_log.py" "$OUT/punisher.log" "${LABEL}_m$M" | tee -a "$B/table_$LABEL.txt"
    # Instructions per frame (the model's ms at MHZ), 3-25 s into play: game thread, render thread, others.
    python3 -I "$ROOT/tools/qa/vita_prof.py" report "$OUT/prof" "${BUILD:-$ROOT/build-vita}/punisher" --from 3 --to 25 \
        --mhz "$MHZ" --top 0 2>&1 | grep -E "^(window|thread)" | sed "s/^/    ${LABEL}_m$M: /" | tee -a "$B/table_$LABEL.txt"
    # The report is printed: the snapshots (the bulk of the disk use) go unless KEEP_SNAPS=1.
    [ -n "${KEEP_SNAPS:-}" ] || rm -rf "$OUT/prof/snaps"
done
