#!/bin/bash
# tools/qa/mission_select.sh for the Vita build in Vita3K (tools/qa_vita3k.sh):
# the "V PIRATE" profile, mission N of the war zone, its cutscene shot and
# skipped, a walk, fire, slaughter mode, with screenshots named as the Mac
# script's, so the two runs compare side by side (tools/qa/side_by_side.py).
#
# The menus are a fixed script (their timing does not change); from START MISSION
# on, this script follows the game's log and appends actions to
# ux0:data/punisher/input_more.txt (platform_common.c), since Vita3K's loading time
# varies by minutes. A scene (a cutscene or play) is running between the game's
# "timeSetEvent ... -> 00539780" and "timeKillEvent: timer 1 (00539780)"; loading
# screens run another timer. Esc (skip) goes only to a scene still running, since
# Esc in play opens the pause menu.
# TRACE=1 logs the draws of one gameplay frame (at 07_walk) (the d3d8 trace) into punisher.log.
# PROFILE_DOWN=n: the profile n below the first (default 1, "V PIRATE"; 0 = the first).
# usage: [PROFILE_DOWN=n] [AIM=n] [LIFE="f ..."] [PADS="n ..."] [SKIPS=n] [ROUNDS=n] [KEYS="hex ..."] [DIAGS="n ..."] [SKIPDRAWS="a-b ..."] [TRACE=1] tools/qa/vita_mission.sh <mission index> [out dir]
set -u
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
M=${1:?usage: vita_mission.sh <mission index> [out dir]}
OUT=${2:-$ROOT/build-vita/qa_mission_$M}
# Cutscenes played before the fight (an extra Esc opens the pause menu): seen in the sweep.
case $M in 0|1|4|8|9) DEF_SKIPS=2 ;; 11|12) DEF_SKIPS=0 ;; *) DEF_SKIPS=1 ;; esac
SKIPS=${SKIPS:-$DEF_SKIPS}
DATA=$ROOT/build-vita3k-qa/fs/ux0/data/punisher
LOGF=$DATA/punisher.log
MOREF=$DATA/input_more.txt
WAIT=${WAIT:-300}       # seconds for any loading

# The fixed part: profile, war zone, mission N, briefing, START MISSION.
S=""
t=84000
add() { S="${S:+$S,}$t:$1"; }
tap() { add "key+$1"; t=$((t + 200)); add "key-$1"; t=$((t + ${2:-1500})); }
add shot=00_profiles
tap CD
i=0; while [ "$i" -lt "${PROFILE_DOWN:-1}" ]; do tap D0; i=$((i + 1)); done   # 1: "V PIRATE"
MW=${MENU_WAIT:-8000}   # MENU_WAIT=ms: the wait after each menu Enter (a loaded machine needs more)
tap 1C $MW; tap 1C $MW
i=0; while [ "$i" -lt "$M" ]; do tap D0 $((MW / 10 > 600 ? MW / 10 : 600)); i=$((i + 1)); done
add shot=01_war_zone; t=$((t + 300))
tap 1C $MW
add shot=02_briefing; t=$((t + 300))
tap 1C 300
add mark=start_mission

rm -rf "$OUT"; mkdir -p "$OUT"
# A failed vita-elf-create leaves the previous eboot.bin and .vpk in place without
# a visible error: refuse a package older than the program it should carry.
B=${BUILD:-$ROOT/build-vita}
for f in eboot.bin punisher.vpk; do
    if [ ! "$B/$f" -nt "$B/punisher.velf" ]; then
        echo "vita_mission: $B/$f is not newer than punisher.velf: the package is stale; rebuild" >&2
        exit 1
    fi
done
stat -f '%Sm %N' -t '%F %T' "$B/punisher.velf" "$B/eboot.bin" "$B/punisher.vpk" > "$OUT/build_times.txt"
# The previous run's log (qa_vita3k.sh removes it, but only once it starts) and its
# START MISSION mark must not start this run's actions.
rm -f "$LOGF"
CFG=${CFG:-$(printf 'front_touch=0\nrear_touch=0')} MORE=1 TIMEOUT=${TIMEOUT:-1500} \
    "$ROOT/tools/qa_vita3k.sh" "$S" "$OUT" > "$OUT/qa_vita3k.txt" 2>&1 &
RUN=$!
trap 'kill $RUN 2>/dev/null' EXIT INT TERM

alive() { kill -0 "$RUN" 2>/dev/null; }
send() { printf '%s\n' "$1" >> "$MOREF"; }
key() { send "key+$1"; sleep 0.2; send "key-$1"; sleep "${2:-1.5}"; }
shot() { send "shot=$1"; sleep 0.5; }
# Lines of the log after the START MISSION mark matching $1.
count() { tail -n +"$BASE" "$LOGF" 2>/dev/null | grep -ac -- "$1"; }
SCENE_ON='timeSetEvent: timer 1 every 250 ms -> 00539780'
SCENE_OFF='timeKillEvent: timer 1 (00539780)'
# Wait until there are more than $1 scene starts.
wait_scene() {
    local n=$1 start=$SECONDS
    while [ "$(count "$SCENE_ON")" -le "$n" ]; do
        alive || { echo "vita_mission: Vita3K ended while waiting for scene $((n + 1))"; return 2; }
        [ $((SECONDS - start)) -ge "$WAIT" ] && { echo "vita_mission: no scene $((n + 1)) after ${WAIT}s"; return 1; }
        sleep 0.5
    done
    echo "vita_mission: scene $((n + 1)) after $((SECONDS - start)) s"
}

start=$SECONDS
until grep -aq 'mark=start_mission' "$LOGF" 2>/dev/null; do
    alive || { echo "vita_mission: Vita3K ended before START MISSION"; exit 1; }
    [ $((SECONDS - start)) -ge ${START_WAIT:-1200} ] && { echo "vita_mission: no START MISSION after ${START_WAIT:-1200} s"; exit 1; }
    sleep 1
done
BASE=$(grep -an 'mark=start_mission' "$LOGF" | tail -1 | cut -d: -f1)

scenes=0
wait_scene $scenes && scenes=1
sleep 3; shot 03_cutscene
sleep 6; shot 04_cutscene_b
n=0
while [ "$n" -lt "$SKIPS" ]; do
    n=$((n + 1))
    if [ "$(count "$SCENE_OFF")" -lt "$scenes" ]; then
        key 01 1.5; key 1C 0.5
    else
        echo "vita_mission: scene $scenes already over: no Esc"
    fi
    wait_scene $scenes && scenes=$((scenes + 1))
    sleep 3; shot "05_after_skip_$n"
done
# The tips of the first frames of play.
sleep 3; key 1C 3; key 1C 2
for k in ${KEYS:-}; do key "$k" 1; done   # KEYS="12 ...": keys tapped first (12: E, the funeral's "sit up")
send mark=gameplay; send profreset   # (PUN_PROFILE builds: the profile covers the gameplay)
shot 06_gameplay
# AIM=N: the right stick held at 60 %, free, then aiming (button N, hex PadControl: fine aim, a
# toggle in the game), then free again; the log gives each one's speed
# ("controls: look ... counts/s in x")
if [ -n "${AIM:-}" ]; then
  send pad+6; sleep 0.3; send pad-6; sleep 2   # select (continue): the tutorial box away
  send axis2=60; sleep 1.5; shot 06_look_free
  send pad+6; sleep 0.3; send pad-6; sleep 1.5   # the box that follows the first look
  send "pad+$AIM"; sleep 0.2; send "pad-$AIM"; sleep 2.5; shot 06_look_aiming
  send "pad+$AIM"; sleep 0.2; send "pad-$AIM"; sleep 1.5; send axis2=0; sleep 0.5
fi
# LIFE="F ...": the player's health set to F of its most (qa_life.c), the HUD's bar shot with
# the HUD at the 4:3 middle (hud=0) and at the screen's corners (hud=1).
for f in ${LIFE:-}; do
  for h in 0 1; do send "set=hud=$h"; send "life=$f"; sleep 1.5; shot "06_life_${f}_hud$h"; done
done
# PADS="3 ...": controller buttons (PadControl numbers) pressed in play, a shot after each
for p in ${PADS:-}; do send "pad+$p"; sleep 0.4; send "pad-$p"; sleep 0.6; shot "06_pad_$p"; done
send key+11; sleep 5; send key-11; sleep 0.3
shot 07_walk
[ -n "${TRACE:-}" ] && { send trace; sleep 1.5; }
# DIAGS="14 17 ...": one shot per renderer diagnostic mode here (render_gl.c diag_names)
for d in ${DIAGS:-}; do send "diag=$d"; sleep 2.5; shot "07_diag_$d"; done
[ -n "${DIAGS:-}" ] && { send diag=0; sleep 1.5; }
# SKIPDRAWS="0-500 500-1000 ...": one shot per range of the frame's draw calls dropped (skip=A-B)
for r in ${SKIPDRAWS:-}; do send "skip=$r"; sleep 2.5; shot "07_skip_$r"; done
[ -n "${SKIPDRAWS:-}" ] && { send skip=0-0; sleep 1.5; }
for i in 1 2 3 4 5 6; do send lmb; sleep 0.6; done
shot 08_fire
shot 09_fire_b
r=0
while [ "$r" -lt "${ROUNDS:-1}" ]; do   # ROUNDS=n: the fight n times (a longer window to profile)
    for i in 1 2 3 4 5 6 7 8; do send mx+90; sleep 0.2; done
    send key+11; sleep 4; send key-11; sleep 0.3
    shot 10_turned
    key 0F 3
    if [ -n "${SLAUGHTER_MS:-}" ]; then send "slaughter=$SLAUGHTER_MS"; sleep 2; shot 11_slaughter_bw; fi   # the kill's black and white (game_options.c)
    shot 11_slaughter
    for i in 1 2 3 4; do send lmb; sleep 0.6; done
    shot 12_slaughter_fire
    sleep 5
    r=$((r + 1))
done
shot 13_end
sleep 1; send mark=end; sleep 1; send quit
wait "$RUN"
trap - EXIT INT TERM
tail -2 "$OUT/qa_vita3k.txt"
"${QA_PY:-$ROOT/.venv/bin/python}" \
    "$ROOT/tools/qa/contact_sheet.py" "$OUT"
