#!/bin/bash
# Creates the profile "V PIRATE" (the game's cheat name: every mission open in the
# war zone, used by tools/qa/mission_select.sh) through the profile screen: NEW,
# the default name erased, the name typed, OK, difficulty Easy. Run it on a copy
# of the installation's profiles if the user's own must stay untouched.
# usage: tools/qa/make_cheat_profile.sh [build dir] [output dir]
set -u
. "$(dirname "$0")/lib.sh"
qa_start "${1:-$QA_ROOT/build}" "${2:-$QA_ROOT/build/qa_cheat_profile}"
qa_wait_log "str_interface\.bpc" 90 || { [ $? = 2 ] && exit 1; }
sleep 4
qa_key 1C; sleep 3                                       # NEW
for i in 1 2 3 4 5 6 7 8 9 10 11 12; do qa_key 0E; sleep 0.3; done   # erase the default name
for k in 2F 39 19 17 13 1E 14 12; do qa_key $k; sleep 0.3; done     # V PIRATE
qa_shot 01_name
qa_key 1C; sleep 3                                       # OK
qa_shot 02_difficulty
qa_key 1C; sleep 3                                       # Easy
qa_quit
ls "$QA_GAME/profiles"
