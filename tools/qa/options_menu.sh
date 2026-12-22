#!/bin/bash
# The port's pages in the game's OPTIONS menu, off the user's screen: OPTIONS
# with its new rows, DISPLAY before and after Right on DISPLAY MODE (and a few
# frames of the page fading out: the page's own rows until the screen is gone),
# OPTIONS again (the cursor back on DISPLAY), GRAPHICS (RENDER... below: the
# list scrolled), SOUND (master volume one step down), CONTROLLER, CONTROL
# MAPPING, RECOMP, the game's own AUDIO/VIDEO (it must come back unchanged),
# then Esc on OPTIONS: the restart offer (DISPLAY MODE waits for the next start).
# usage: tools/qa/options_menu.sh [build dir] [output dir]
#   QA_LANGUAGE=Francais|Espanol|Italiano: the menus in that language.
# Uses a settings file of its own (PUN_SETTINGS), removed at the start.
set -u
. "$(dirname "$0")/lib.sh"
OUT=${2:-$QA_ROOT/build/qa_options_menu}
export PUN_SETTINGS=${PUN_SETTINGS:-/tmp/pun_qa_options_menu.toml}
rm -f "$PUN_SETTINGS"
[ -n "${QA_LANGUAGE:-}" ] && printf '[General]\nlanguage = "%s"\n' "$QA_LANGUAGE" >"$PUN_SETTINGS"
qa_start "${1:-$QA_ROOT/build}" "$OUT"
qa_wait_log "str_interface\.bpc" 90 || exit 1
sleep 4
qa_key CD; sleep 0.5; qa_key 1C; sleep 3          # profile -> main menu
for i in 1 2 3 4 5; do qa_key D0; sleep 0.4; done  # OPTIONS
qa_key 1C; sleep 2.5
qa_shot 01_options; sleep 0.5
for i in 1 2 3; do qa_key D0; sleep 0.4; done      # DISPLAY
qa_key 1C; sleep 2
qa_shot 02_display; sleep 0.5
qa_key CD; sleep 0.5                               # DISPLAY MODE -> next
qa_shot 03_display_changed; sleep 0.5
qa_key 01                                          # the fade out, frame by frame
for i in 1 2 3 4 5 6; do qa_shot "03_fade_$i"; sleep 0.12; done
sleep 1.5
qa_shot 04_options_back; sleep 0.5                 # the cursor on DISPLAY
qa_key D0; sleep 0.4; qa_key 1C; sleep 2           # GRAPHICS
for i in $(seq 1 16); do qa_key D0; sleep 0.25; done
qa_shot 05_graphics_scrolled; sleep 0.5
qa_key 01; sleep 2
qa_shot "back_01"; sleep 0.3                   # OPTIONS after the page: whole list, cursor on it
qa_key D0; sleep 0.4; qa_key 1C; sleep 2           # SOUND
qa_key CB; sleep 0.5                               # MASTER VOLUME 100 -> 95
qa_shot 06_sound; sleep 0.5
qa_key 01; sleep 2
qa_shot "back_02"; sleep 0.3                   # OPTIONS after the page: whole list, cursor on it
qa_key D0; sleep 0.4; qa_key 1C; sleep 2           # CONTROLLER
qa_shot 07_controller; sleep 0.5
qa_key 01; sleep 2
qa_shot "back_03"; sleep 0.3                   # OPTIONS after the page: whole list, cursor on it
qa_key D0; sleep 0.4; qa_key 1C; sleep 2           # CONTROL MAPPING
qa_key D0; sleep 0.4
qa_shot 08_mapping; sleep 0.5
for i in $(seq 1 14); do qa_key D0; sleep 0.25; done
qa_shot 09_mapping_scrolled; sleep 0.5
qa_key 01; sleep 2
qa_shot "back_04"; sleep 0.3                   # OPTIONS after the page: whole list, cursor on it
qa_key D0; sleep 0.4; qa_key 1C; sleep 2           # RECOMP
qa_shot 10_recomp; sleep 0.5
qa_key 01; sleep 2
qa_shot "back_05"; sleep 0.3                   # OPTIONS after the page: whole list, cursor on it
for i in $(seq 1 6); do qa_key C8; sleep 0.4; done  # AUDIO/VIDEO
qa_key 1C; sleep 2
qa_shot 11_audio_video; sleep 0.5
qa_key 01; sleep 2
qa_key 01; sleep 2                                 # Esc on OPTIONS: restart?
qa_shot 12_restart_offer; sleep 0.5
qa_quit
qa_finish
grep -q '^display_mode = "Borderless"' "$PUN_SETTINGS" && echo "settings: display_mode saved" || echo "settings: display_mode NOT saved"
grep -q '^master_volume = 95' "$PUN_SETTINGS" && echo "settings: master_volume saved" || echo "settings: master_volume NOT saved"
grep -E "menu: (page|restart|OPTIONS)" "$OUT/run.log" | head -20
