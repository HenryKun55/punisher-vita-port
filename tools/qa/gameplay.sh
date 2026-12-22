#!/bin/bash
# The path to the first mission (as to_mission.sh), both cutscenes skipped
# (Esc, Enter), then a short walk in the alley with screenshots of the player:
# standing, walking forward (W held), turned with the mouse, walking again.
# Covers the lit models of the street cutscene and the gameplay rendering (the
# player model, its projected shadow, the alley). Needs a profile already created.
# Takes ~100 s.
# usage: tools/qa/gameplay.sh [build dir] [output dir]
# PUN_QA_TRACE=1 also logs the draws of one gameplay frame (the d3d8 trace).
# output dir: run.log, stdout.txt, NN_*.png screenshots, contact_sheet.png
set -u
. "$(dirname "$0")/lib.sh"
qa_start "${1:-$QA_ROOT/build}" "${2:-$QA_ROOT/build/qa_gameplay}"

qa_wait_log "str_interface\.bpc" 90 || { [ $? = 2 ] && exit 1; }
sleep 4
# profiles -> profile -> apartment -> war zone -> briefing -> START MISSION
for k in CD 1C 1C 1C 1C 1C; do
    qa_key "$k"
    sleep 3.5
    qa_alive || { echo "qa: the game exited"; qa_finish; exit 1; }
done
# The mission loads and its cutscene (the cell) starts; skip it (Esc opens the
# skip prompt, Enter takes it). Then the street cutscene: shots of its lit
# models (the Punisher, cars, people), and skipped the same way.
sleep 6
qa_shot 01_cutscene
sleep 0.5
qa_key 01; sleep 1; qa_key 1C
sleep 4
qa_shot 02_street
sleep 6
qa_shot 03_street_b
qa_key 01; sleep 1; qa_key 1C
# The alley loads (~8 s); the movement tip waits for Enter.
sleep 8
qa_shot 04_gameplay_tip
qa_key 1C
sleep 1.5
qa_send "mark=gameplay"
qa_shot 05_gameplay
[ -n "${PUN_QA_TRACE:-}" ] && qa_send trace
sleep 0.3
qa_shot 06_gameplay_b
qa_send key+11            # W: walk forward
sleep 2
qa_shot 07_walk
sleep 0.3
qa_shot 08_walk_b
sleep 1
qa_send key-11
qa_key 1C                 # the next tip (options menu)
for i in 1 2 3 4 5 6 7 8; do qa_send mx+80; sleep 0.1; done   # turn right
sleep 1
qa_shot 09_turned
sleep 0.3
qa_shot 10_turned_b
qa_send key+11
sleep 2
qa_send key-11
sleep 0.5
qa_shot 11_walk_again
sleep 0.5
qa_send "mark=end"
qa_quit
qa_finish gameplay
