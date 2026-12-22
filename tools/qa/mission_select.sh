#!/bin/bash
# Visual coverage of any mission (docs/VISUAL_QA.md): through a profile named
# "V PIRATE" (the game's own cheat: every mission open in the war zone), into
# mission N of the war zone list (0 = Crackhouse ... 16 = Ryker's Island), its
# cutscene shot and skipped, then a short scripted fight: walk, fire, slaughter
# mode (Tab), with screenshots. Needs the "V PIRATE" profile as the second one of
# the profile list (tools/qa/make_cheat_profile.sh creates it).
# Takes ~100 s plus the mission's loading.
# usage: [AIM=n] [LIFE="f ..."] [PADS="n ..."] [SKIPS=n] [DIAGS="n ..."] [SKIPDRAWS="a-b ..."] [PUN_QA_TRACE=1] tools/qa/mission_select.sh <mission index> [build dir] [output dir]
# PUN_QA_TRACE=1 also logs the draws of one gameplay frame (at 07_walk) (the d3d8 trace).
set -u
. "$(dirname "$0")/lib.sh"
M=${1:?usage: mission_select.sh <mission index> [build dir] [output dir]}
qa_start "${2:-$QA_ROOT/build}" "${3:-$QA_ROOT/build/qa_mission_$M}"
# Cutscenes played before the fight (an extra Esc opens the pause menu): seen in the sweep.
case $M in 0|1|4|8|9) DEF_SKIPS=2 ;; 11|12) DEF_SKIPS=0 ;; *) DEF_SKIPS=1 ;; esac
SKIPS=${SKIPS:-$DEF_SKIPS}

qa_wait_log "str_interface\.bpc" 90 || { [ $? = 2 ] && exit 1; }
sleep 4
step() { qa_key "$1"; sleep "${2:-1.5}"; qa_alive || { echo "qa: the game exited"; qa_finish; exit 1; }; }
# profiles: right to the first profile, down to "V PIRATE"; apartment: WAR ZONE
step CD; step D0; step 1C 4; step 1C 4
i=0; while [ "$i" -lt "$M" ]; do step D0 0.4; i=$((i + 1)); done
qa_shot 01_war_zone
step 1C 4                     # the mission's briefing
qa_shot 02_briefing
step 1C 1                     # START MISSION: loading, then the cutscene
qa_wait_log "frametime 10s" 5 > /dev/null
sleep 14
qa_shot 03_cutscene
sleep 4
qa_shot 04_cutscene_b
# Skip the cutscenes: Esc opens the skip prompt, Enter takes it. SKIPS (default per
# mission, above) is how many the mission plays before the fight (an extra Esc would open the
# pause menu). The tips wait for Enter.
n=0
while [ "$n" -lt "$SKIPS" ]; do
    qa_key 01; sleep 1; qa_key 1C; sleep 8
    n=$((n + 1))
    qa_shot "05_after_skip_$n"
done
sleep 3; qa_key 1C; sleep 2; qa_key 1C; sleep 1
qa_send "mark=gameplay"
qa_shot 06_gameplay
# AIM=N: the right stick held at 60 %, free, then aiming (button N, hex PadControl: fine aim, a
# toggle in the game), then free again; the log gives each one's speed
# ("controls: look ... counts/s in x")
if [ -n "${AIM:-}" ]; then
  qa_send axis2=60; sleep 1.5; qa_shot 06_look_free
  qa_send "pad+$AIM"; sleep 0.2; qa_send "pad-$AIM"; sleep 1.5; qa_shot 06_look_aiming
  qa_send "pad+$AIM"; sleep 0.2; qa_send "pad-$AIM"; sleep 1.5; qa_send axis2=0; sleep 0.5
fi
# PADS="3 ...": controller buttons (PadControl numbers) pressed in play, a shot after each
# LIFE="F ...": the player's health set to F of its most (qa_life.c), the HUD's bar shot with
# the HUD at the 4:3 middle (hud=0) and at the screen's corners (hud=1, with widescreen).
for f in ${LIFE:-}; do
  for h in 0 1; do qa_send "set=hud=$h"; qa_send "life=$f"; sleep 0.8; qa_shot "06_life_${f}_hud$h"; done
done
for p in ${PADS:-}; do qa_send "pad+$p"; sleep 0.4; qa_send "pad-$p"; sleep 0.6; qa_shot "06_pad_$p"; done
qa_send key+11; sleep 2.5; qa_send key-11      # W: walk forward
qa_shot 07_walk
[ -n "${PUN_QA_TRACE:-}" ] && { qa_send trace; sleep 0.5; }
# DIAGS="14 17 ...": one shot per renderer diagnostic mode here (render_gl.c diag_names);
# SKIPDRAWS="0-500 ...": one per range of the frame's draw calls dropped (skip=A-B)
for d in ${DIAGS:-}; do qa_send "diag=$d"; sleep 1; qa_shot "07_diag_$d"; sleep 0.3; done
[ -n "${DIAGS:-}" ] && qa_send diag=0
for r in ${SKIPDRAWS:-}; do qa_send "skip=$r"; sleep 1; qa_shot "07_skip_$r"; sleep 0.3; done
[ -n "${SKIPDRAWS:-}" ] && qa_send skip=0-0
for i in 1 2 3 4 5 6; do qa_send lmb; sleep 0.25; done   # fire
qa_shot 08_fire
sleep 0.3
qa_shot 09_fire_b
for i in 1 2 3 4 5 6 7 8; do qa_send mx+90; sleep 0.1; done   # turn right
qa_send key+11; sleep 2; qa_send key-11
qa_shot 10_turned
qa_key 0F; sleep 1.5          # Tab: slaughter mode
qa_shot 11_slaughter
for i in 1 2 3 4; do qa_send lmb; sleep 0.25; done
qa_shot 12_slaughter_fire
sleep 3
qa_shot 13_end
qa_send "mark=end"
qa_quit
qa_finish gameplay
