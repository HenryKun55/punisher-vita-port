#!/bin/bash
# The F10 settings overlay over the profile menu, off the user's screen: a shot
# without it, with it open, after changing settings through the scripted input
# (set=KEY=N, as the overlay does), and closed again with the FPS counter on.
# usage: tools/qa/overlay.sh [build dir] [output dir]
# Uses a settings file of its own (PUN_SETTINGS), removed at the start.
set -u
. "$(dirname "$0")/lib.sh"
OUT=${2:-$QA_ROOT/build/qa_overlay}
export PUN_SETTINGS=${PUN_SETTINGS:-/tmp/pun_qa_overlay.toml}
rm -f "$PUN_SETTINGS"
qa_start "${1:-$QA_ROOT/build}" "$OUT"
qa_wait_log "str_interface\.bpc" 90 || { [ $? = 2 ] && exit 1; }
sleep 4
qa_shot 01_menu
sleep 1
qa_send "overlay=1"
sleep 1
qa_shot 02_overlay_open
sleep 1
qa_send "set=show_fps=1"
qa_send "set=msaa=8"
qa_send "set=render_scale=150"
sleep 1
qa_shot 03_overlay_changed
sleep 1
qa_send "overlay=0"
sleep 1
qa_shot 04_closed_fps
sleep 1
qa_quit
qa_finish
echo "settings written:"; grep -E "^(show_fps|msaa|render_scale) " "$PUN_SETTINGS"
