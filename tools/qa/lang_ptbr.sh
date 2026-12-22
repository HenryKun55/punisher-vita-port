#!/bin/bash
# The game in Brazilian Portuguese, off the user's screen, with screenshots of
# every screen with text: profiles, main menu, OPTIONS and the port's pages,
# the war zone (mission select), a briefing, the loading screen, the mission's
# cutscene and gameplay (objectives, prompts, subtitles: turned on in GAME
# SETTINGS), the pause menu.
# usage: [PROFILE_DOWN=n] tools/qa/lang_ptbr.sh [mission index] [build dir] [output dir]
# Missions past the first need the "V PIRATE" profile (tools/qa/make_cheat_profile.sh):
# PROFILE_DOWN=1.
# TEXDUMP=1 also dumps every texture (textures/dump beside the game) to find the
# ones with English drawn in them.
set -u
. "$(dirname "$0")/lib.sh"
M=${1:-0}
export PUN_SET_language=5
export PUN_SET_skip_intro=1
export PUN_SETTINGS=${PUN_SETTINGS:-/tmp/pun_qa_lang_ptbr.toml}
rm -f "$PUN_SETTINGS"
[ -n "${TEXDUMP:-}" ] && export PUN_SET_texture_dump=1
qa_start "${2:-$QA_ROOT/build}" "${3:-$QA_ROOT/build/qa_ptbr_$M}"
case $M in 0|1|4|8|9) DEF_SKIPS=2 ;; 11|12) DEF_SKIPS=0 ;; *) DEF_SKIPS=1 ;; esac
SKIPS=${SKIPS:-$DEF_SKIPS}
qa_wait_log "str_interface\.bpc" 90 || { [ $? = 2 ] && exit 1; }
sleep 4
step() { qa_key "$1"; sleep "${2:-1.5}"; qa_alive || { echo "qa: the game exited"; qa_finish; exit 1; }; }
shot() { qa_shot "$1"; sleep 0.5; }

shot 01_profiles
step CD 1                     # right to the first profile
# PROFILE_DOWN=n: n profiles further down ("V PIRATE", second, opens every mission)
i=0; while [ "$i" -lt "${PROFILE_DOWN:-0}" ]; do step D0 0.5; i=$((i + 1)); done
shot 02_profile_selected
step 1C 3; shot 03_main_menu
# OPTIONS and its pages (the game's three, then the port's six)
for i in 1 2 3 4 5; do step D0 0.4; done
step 1C 2.5; shot 04_options
step 1C 2; shot 05_controls; step 01 2
step D0 0.4; step D0 0.4; step 1C 2; shot 07_audio_video; step 01 2
for p in display graphics sound controller mapping recomp; do
    step D0 0.4; step 1C 2; shot "08_$p"; step 01 2
done
# GAME SETTINGS last: SUBTITLES on (Enter); leaving asks "accept the changes?"
# (NO selected): YES.
for i in 1 2 3 4 5 6 7; do step C8 0.4; done   # RECOMP (row 8) up to GAME SETTINGS (row 1)
step 1C 2; shot 06_game_settings
for i in 1 2 3; do step D0 0.4; done
step 1C 1; shot 06_subtitles_on
step 01 1.5; shot 06_accept; step CB 0.5; step 1C 3
step 01 3; shot 06_main_menu   # back to the main menu
for i in 1 2 3 4 5; do step C8 0.4; done
step 1C 4; shot 09_war_zone   # WAR ZONE
i=0; while [ "$i" -lt "$M" ]; do step D0 0.4; i=$((i + 1)); done
shot 10_war_zone_mission
step 1C 4; shot 11_briefing
qa_key 1C; sleep 2; shot 12_loading
qa_wait_log "frametime 10s" 5 > /dev/null
sleep 10; shot 13_cutscene
sleep 4; shot 14_cutscene_b
n=0
while [ "$n" -lt "$SKIPS" ]; do
    qa_key 01; sleep 1; shot "15_skip_menu_$n"; qa_key 1C; sleep 8
    n=$((n + 1))
    shot "16_after_skip_$n"
done
sleep 3; qa_key 1C; sleep 2; qa_key 1C; sleep 1
qa_send "mark=gameplay"
shot 17_gameplay
qa_send key+11; sleep 2.5; qa_send key-11
shot 18_walk
sleep 4; shot 19_gameplay_b
step 01 2; shot 20_pause
step D0 0.4; shot 21_pause_b
step 01 2
sleep 6; shot 22_gameplay_c
for i in 1 2 3 4 5 6; do qa_send key+11; sleep 2; qa_send key-11; sleep 2; shot "23_walk_$i"; done
qa_send "mark=end"
qa_quit
qa_finish gameplay
grep -E "lang:|language" "$QA_LOG" | head -20
