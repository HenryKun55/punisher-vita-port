#!/bin/bash
# Widescreen culling check (shim/src/wide_cull.c): the path to the first mission's
# alley (as gameplay.sh), then a slow turn of the camera, a step at a time; at each
# step one shot with the game culling at the widened view (wide_cull on) and one
# at its own 4:3 view (off), held ~2 s each so the perf lines (draws a frame,
# PUN_OVERLAY) fall inside. The window's aspect comes from PUN_WINDOW (e.g.
# 1600x900, 2100x900, 1280x960). Settings in a copy (the user's file untouched).
# usage: [STEPS=n] [STEP_MX=n] tools/qa/wide_turn.sh [build dir] [output dir]
# output: NN_<step>_on.png / NN_<step>_off.png, draws.txt (draws a frame per step)
set -u
. "$(dirname "$0")/lib.sh"
OUT=${2:-$QA_ROOT/build/qa_wide_turn}
STEPS=${STEPS:-8}
STEP_MX=${STEP_MX:-60}
export PUN_OVERLAY=1
export PUN_SETTINGS=$(mktemp -d)/punisher.toml
qa_start "${1:-$QA_ROOT/build}" "$OUT"

qa_wait_log "str_interface\.bpc" 90 || { [ $? = 2 ] && exit 1; }
sleep 4
for k in CD 1C 1C 1C 1C 1C; do
    qa_key "$k"
    sleep 3.5
    qa_alive || { echo "qa: the game exited"; exit 1; }
done
sleep 6
qa_key 01; sleep 1; qa_key 1C
sleep 10
qa_key 01; sleep 1; qa_key 1C
sleep 8
qa_key 1C                 # the movement tip
sleep 1.5
qa_key 1C                 # the next tip
sleep 1
for s in $(seq 0 "$STEPS"); do
    n=$(printf '%02d' "$s")
    for v in 1 0; do
        tag=$([ $v = 1 ] && echo on || echo off)
        qa_send "set=wide_cull=$v"
        qa_send "mark=s${n}_$tag"
        sleep 2.2
        qa_shot "${n}_$tag"
        sleep 0.3
    done
    qa_alive || { echo "qa: the game exited"; exit 1; }
    for i in 1 2; do qa_send "mx+$((STEP_MX / 2))"; sleep 0.1; done
    sleep 0.5
done
qa_send "set=wide_cull=1"
qa_send "mark=end"
qa_quit
# draws a frame in each held state: the perf lines (once a second) logged before
# the line that closes its frame-time segment ("frametime segment NAME")
awk '/perf: .* draws ->/ { match($0, /[0-9]+ draws/); buf = buf " " substr($0, RSTART, RLENGTH - 6) }
     /frametime segment / { if (match($0, /s[0-9][0-9]_(on|off)/)) print substr($0, RSTART, RLENGTH) ":" buf; buf = "" }' \
    "$QA_LOG" | sort > "$QA_OUT/draws.txt"
cat "$QA_OUT/draws.txt"
grep -E "wide cull|FATAL|missing import" "$QA_LOG" | head -5
"$QA_PY" "$QA_ROOT/tools/qa/contact_sheet.py" "$QA_OUT" > /dev/null 2>&1
