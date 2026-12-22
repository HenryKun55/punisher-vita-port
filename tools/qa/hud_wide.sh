#!/bin/bash
# The HUD with widescreen (shim/src/hud_anchor.c): the path to the first mission's
# alley (as gameplay.sh), then at a few moments (the movement tip up, playing,
# turned, walking) one shot with the HUD at the wide screen's corners (hud on)
# and one in its 4:3 middle (hud off), and the margin at 0 and 10 %; the pause
# menu, which keeps its 4:3 middle. The window's aspect comes from PUN_WINDOW
# (1600x900, 2100x900...). Settings in a copy (the user's file untouched).
# PUN_QA_TRACE=1 also logs the HUD's anchors of one frame (the d3d8 trace).
# usage: tools/qa/hud_wide.sh [build dir] [output dir]
set -u
. "$(dirname "$0")/lib.sh"
export PUN_SETTINGS=$(mktemp -d)/punisher.toml
qa_start "${1:-$QA_ROOT/build}" "${2:-$QA_ROOT/build/qa_hud_wide}"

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
ab() {   # ab NAME: the same frame with the HUD at the corners and in the 4:3 middle
    qa_send "set=hud=1"; sleep 0.4; qa_shot "$1_corners"; sleep 0.3
    qa_send "set=hud=0"; sleep 0.4; qa_shot "$1_43"; sleep 0.3
    qa_send "set=hud=1"
}
ab 01_tip                    # the movement tip waits for Enter
[ -n "${PUN_QA_TRACE:-}" ] && { qa_send trace; sleep 0.5; }
qa_key 1C; sleep 1.5
ab 02_tip2                   # the next tip
qa_key 1C; sleep 1
ab 03_play
qa_send "set=hud_margin=0"; sleep 0.4; qa_shot 03_play_margin0; sleep 0.3
qa_send "set=hud_margin=10"; sleep 0.4; qa_shot 03_play_margin10; sleep 0.3
qa_send "set=hud_margin=2"
for i in 1 2 3 4 5 6; do qa_send mx+80; sleep 0.1; done
qa_send key+11; sleep 1.5; qa_send key-11
ab 04_turned_walk
qa_key 01; sleep 1.5          # the pause menu
ab 05_pause
qa_key 01; sleep 1
qa_quit
grep -E "FATAL|missing import" "$QA_LOG" | head -5
"$QA_PY" "$QA_ROOT/tools/qa/contact_sheet.py" "$QA_OUT" > /dev/null 2>&1
