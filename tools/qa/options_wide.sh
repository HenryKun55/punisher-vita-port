#!/bin/bash
# The OPTIONS menu and every page in it (the game's and the port's,
# shim/src/menu_options.c) with widescreen, each shot with the menus over the
# whole width ("_wide", menus=1) and in the 4:3 middle ("_43"), the same frame.
# The window's aspect from PUN_WINDOW (1600x900, 960x544...); PUN_LANG=n sets
# the language first. Settings in a copy (the user's file untouched).
# usage: tools/qa/options_wide.sh [build dir] [output dir]
set -u
. "$(dirname "$0")/lib.sh"
export PUN_SETTINGS=$(mktemp -d)/punisher.toml
printf 'skip_intro = true\n' > "$PUN_SETTINGS"
[ -n "${PUN_LANG:-}" ] && printf 'language = %s\n' "$PUN_LANG" >> "$PUN_SETTINGS"
qa_start "${1:-$QA_ROOT/build}" "${2:-$QA_ROOT/build/qa_options_wide}"

step() { qa_key "$1"; sleep "${2:-1.2}"; qa_alive || { echo "qa: the game exited"; qa_finish; exit 1; }; }
ab() {   # ab NAME: the same frame wide and in the 4:3 middle
    qa_send "set=menus=1"; sleep 0.6; qa_shot "$1_wide"; sleep 0.3
    qa_send "set=menus=0"; sleep 0.6; qa_shot "$1_43"; sleep 0.3
    qa_send "set=menus=1"
}
qa_wait_log "str_interface\.bpc" 90 || { [ $? = 2 ] && exit 1; }
sleep 4
step CD; step D0; step 1C 4                       # profile -> apartment
for i in 1 2 3 4 5; do step D0 0.4; done; step 1C 2.5   # OPTIONS
ab 00_options
# every row of OPTIONS: open it, shoot it, back (Esc)
for row in 0 1 2 3 4 5 6 7 8; do
    step 1C 2.5
    ab "$(printf '%02d' $((row + 1)))_row$row"
    [ "$row" = 0 ] && { qa_send trace; sleep 0.8; }
    step 01 2.5
    step D0 0.6
done
qa_quit
"$QA_PY" "$QA_ROOT/tools/qa/contact_sheet.py" "$QA_OUT" > /dev/null 2>&1
