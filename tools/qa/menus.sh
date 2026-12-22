#!/bin/bash
# Fast smoke test (< 60 s), off the user's screen: boots, waits for the profile
# screen, takes a screenshot, moves to the existing profile and back, quits.
# Prints the frame-time summary of the time in the menu (segment "menu").
# usage: tools/qa/menus.sh [build dir] [output dir]
set -u
. "$(dirname "$0")/lib.sh"
qa_start "${1:-$QA_ROOT/build}" "${2:-$QA_ROOT/build/qa_menus}"
qa_wait_log "str_interface\.bpc" 60 || { [ $? = 2 ] && exit 1; }
sleep 3
qa_send "mark=menu"
qa_shot 01_profiles
sleep 0.5
qa_key CD          # right: the existing profile
sleep 1.5
qa_shot 02_profile_selected
sleep 0.5
qa_key CB          # left: back to NEW
sleep 1.5
qa_shot 03_back
sleep 0.5
qa_send "mark=end"
qa_quit
qa_finish menu
