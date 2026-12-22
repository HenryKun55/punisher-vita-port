#!/bin/bash
# Plays the scripted path to the first mission, off the user's screen, with
# screenshots: profiles -> right to the existing profile -> Enter x6 (apartment,
# war zone, briefing, START MISSION, cutscene) -> stays in the mission -> quit.
# Needs a profile already created. Prints the frame-time summary of the time in
# the mission (log segment "mission").
# usage: tools/qa/to_mission.sh [build dir] [output dir] [seconds in the mission]
# output dir: run.log, stdout.txt, NN_*.png screenshots, contact_sheet.png
set -u
. "$(dirname "$0")/lib.sh"
STAY=${3:-20}
qa_start "${1:-$QA_ROOT/build}" "${2:-$QA_ROOT/build/qa}"

# The intro movie (~28 s) and the menu load: the profile screen follows the
# menu's loading timer; fall back on time if the log line never shows.
qa_wait_log "str_interface\.bpc" 90 || { [ $? = 2 ] && exit 1; }
sleep 4
STEPS=(CD 1C 1C 1C 1C 1C 1C)
NAMES=(profiles profile_selected apartment war_zone briefing start_mission cutscene)
for i in "${!STEPS[@]}"; do
    qa_shot "$(printf '%02d' $((i + 1)))_${NAMES[$i]}"
    sleep 0.5
    qa_key "${STEPS[$i]}"
    sleep 3.5
    qa_alive || { echo "qa: the game exited"; qa_finish; exit 1; }
done
qa_send "mark=mission"
qa_send profreset   # profiler build: the profile covers the mission only
qa_shot 08_mission_start
half=$((STAY / 2))
sleep "$half"
qa_shot 09_mission_mid
sleep $((STAY - half))
qa_shot 10_mission_end
sleep 0.5
qa_send "mark=end"
qa_quit
qa_finish mission
