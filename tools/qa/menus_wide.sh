#!/bin/bash
# The game's 2D with widescreen (shim/src/hud_anchor.c): the menus (profiles,
# apartment, war zone, briefing), the first mission's cutscene caption, the
# movement tip and a speech subtitle in play, the pause menu, the options and
# the port's DISPLAY page (its options for this); at
# each one shot with the menus over the whole width and the subtitles at the
# sides (menus=1, subtitles=1: "_wide") and one with both in the 4:3 middle
# ("_43"), the same frame. The window's aspect comes from PUN_WINDOW (1600x900,
# 2100x900...); PUN_LANG=n sets the language first (punisher.toml's language).
# Settings in a copy (the user's file untouched).
# usage: tools/qa/menus_wide.sh [build dir] [output dir]
set -u
. "$(dirname "$0")/lib.sh"
export PUN_SETTINGS=$(mktemp -d)/punisher.toml
[ -n "${PUN_LANG:-}" ] && printf 'language = %s\nskip_intro = true\n' "$PUN_LANG" > "$PUN_SETTINGS"
qa_start "${1:-$QA_ROOT/build}" "${2:-$QA_ROOT/build/qa_menus_wide}"

step() { qa_key "$1"; sleep "${2:-1.5}"; qa_alive || { echo "qa: the game exited"; qa_finish; exit 1; }; }
ab() {   # ab NAME: the same frame wide and in the 4:3 middle
    qa_send "set=menus=1"; qa_send "set=subtitles=1"; sleep 0.6; qa_shot "$1_wide"; sleep 0.3
    qa_send "set=menus=0"; qa_send "set=subtitles=0"; sleep 0.6; qa_shot "$1_43"; sleep 0.3
    qa_send "set=menus=1"; qa_send "set=subtitles=1"
}
if [ -z "${PUN_LANG:-}" ]; then   # the intro movie: black sides, never the movie stretched or twice
    qa_wait_log "BinkOpen.*intro" 60 > /dev/null; sleep 6
    qa_shot 00_intro_movie
fi
qa_wait_log "str_interface\.bpc" 90 || { [ $? = 2 ] && exit 1; }
sleep 4
ab 01_profiles
step CD; step D0; step 1C 4
ab 02_apartment
step 1C 0.7
qa_shot 02b_war_zone_movie     # the apartment's movie to the war zone
sleep 3.3
ab 03_war_zone
step 1C 4
ab 04_briefing
step 1C 1
sleep 0.8; ab 05_loading
qa_wait_log "frametime 10s" 5 > /dev/null
sleep 9; ab 06_caption
qa_key 01; sleep 6; qa_key 01; sleep 8
ab 07_tip
qa_key 1C; sleep 1.5
ab 08_subtitle
qa_key 1C; sleep 1
qa_key 01; sleep 1.5
ab 09_pause
qa_key 1C; sleep 2
ab 10_options
sleep 1; for i in 1 2 3; do qa_key D0; sleep 0.6; done; qa_key 1C; sleep 2   # DISPLAY (CONTROLS first): the port's page
ab 11_display
for i in 1 2 3 4 5 6 7 8 9 10; do qa_key D0; sleep 0.3; done    # down to the HUD and menus options
ab 12_display_options
qa_quit
grep -E "FATAL|missing import" "$QA_LOG" | head -5
"$QA_PY" "$QA_ROOT/tools/qa/contact_sheet.py" "$QA_OUT" > /dev/null 2>&1
