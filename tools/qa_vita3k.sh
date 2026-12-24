#!/bin/sh
# Automated visual check of the Vita build in Vita3K: boots the game, plays a
# scripted input (ux0:data/punisher/input.txt, the PUN_INPUT syntax of
# shim/src/platform_common.c), captures the Vita3K window at every "shot=NAME" of
# the script into $OUT/NAME.png and stops at "quit" (or the timeout).
#
# It runs its own Vita3K instance on its own file system (build-vita3k-qa: the
# firmware copied once from the normal one, the app installed from the build every
# run), so it never touches the normal Vita3K installation and can run while
# someone plays there.
#
# usage: tools/qa_vita3k.sh "<script>" [out dir]
#   e.g. tools/qa_vita3k.sh "40000:shot=intro,90000:shot=profiles,91000:quit"
#   (times are the game's milliseconds from its first input poll)
# env:   BUILD   Vita build directory (default build-vita)
#        MHZ     emulated CPU clock (default 444; the timing then resembles hardware's)
#        CORES   guest threads running at once (VITA3K_CORES; the Vita has 3)
#        CFG     contents of ux0:data/punisher/punisher.cfg for the run (default: the touch
#                panels off, since Vita3K turns host mouse clicks into touches; gpu_vb_settle=1
#                is added unless CFG sets it)
#        VITA3K  Vita3K binary (default the local source build)
#        TIMEOUT seconds (default 300)
#        LAYOUT  how the install sits in the QA file system (default: pc -> gamedata/pc itself):
#                ok       pc/ with links to the install, a copy of profiles/ (nothing of yours is written)
#                nopc     pun.exe, dvd_pc/ straight in ux0:data/punisher/ (an install mistake)
#                flat     dvd_pc/ holds the packfiles, no data/ level (an install mistake)
#                thepunisher  the same as ok, in ux0:data/The Punisher/pc
#                partial  pun.exe and only some of the packfiles (the message "incomplete")
#                empty    nothing installed (the message "not found")
#                The message layouts end at the screenshot of the message (message.png).
#        PRESS   1: on the message layouts, after message.png press Cross (a real key sent to the
#                Vita3K process, no focus taken) and report the seconds until the game closes
#        QA_FILE a QA autoplay file (tools/qa/chop2_autoplay.sh) copied to ux0:data/punisher/qa_autoplay.txt for the
#                run (shim/src/qa_level.c: it also drives the input and puts the profiles in profiles_qa)
#        MORE    1: an empty ux0:data/punisher/input_more.txt, read by the game as it runs
#                (platform_common.c): a driver appends actions when the log says so
#                (tools/qa/vita_mission.sh)
set -u
ROOT=$(cd "$(dirname "$0")/.." && pwd)
SCRIPT=${1:?usage: tools/qa_vita3k.sh "<script>" [out dir]}
OUT=${2:-$ROOT/build-vita/qa}
BUILD=${BUILD:-$ROOT/build-vita}
VITA3K=${VITA3K:-$HOME/Documents/workspace/games/Vita3K/build/macos-ninja/bin/Release/Vita3K.app/Contents/MacOS/Vita3K}
TIMEOUT=${TIMEOUT:-300}
MAIN="$HOME/Library/Application Support/Vita3K/Vita3K"
# The firmware is in the normal instance's file system: its config.yml pref-path.
MAIN_FS=$(sed -n 's/^pref-path: *//p' "$MAIN/config.yml")
MAIN_FS=${MAIN_FS%/ux0/../}
MAIN_FS=${MAIN_FS%/}
[ -d "$MAIN_FS/vs0" ] || MAIN_FS="$MAIN/fs"
HOME_QA="$ROOT/build-vita3k-qa"
FS="$HOME_QA/fs"
CONF="$HOME_QA/config.yml"
APP="$FS/ux0/app/PUNR00001"
DATA="$FS/ux0/data/punisher"
LOG=${TMPDIR:-/tmp}/pun_qa_vita3k.log
MATCH="$CONF"   # in this instance's command line only

[ -f "$BUILD/punisher.vpk" ] || { echo "no $BUILD/punisher.vpk; build first" >&2; exit 1; }
BUILD=$(cd "$BUILD" && pwd)   # absolute: the install below runs in another directory
OUT=$(mkdir -p "$OUT" && cd "$OUT" && pwd)
[ -x "$VITA3K" ] || { echo "no Vita3K at $VITA3K" >&2; exit 1; }
if pgrep -f "$MATCH" > /dev/null; then
    echo "a QA Vita3K instance is already running" >&2
    exit 1
fi

# The QA file system: the firmware partitions from the normal one, once.
if [ ! -d "$FS/vs0" ]; then
    mkdir -p "$FS"
    for p in os0 vs0 vd0 ur0 sa0 pd0 tm0 ud0 gro0 grw0 imc0 xmc0 uma0 sd0 host0; do
        if [ -d "$MAIN_FS/$p" ]; then cp -R "$MAIN_FS/$p" "$FS/$p"; else mkdir -p "$FS/$p"; fi
    done
    mkdir -p "$FS/ux0/app" "$FS/ux0/data" "$FS/ux0/user"
    [ -d "$MAIN_FS/ux0/user" ] && cp -R "$MAIN_FS/ux0/user/." "$FS/ux0/user/"
fi
sed "s|^pref-path:.*|pref-path: $FS|" "$MAIN/config.yml" > "$CONF"
# VITA3K_PREF_PATH (the local Vita3K build) sets this run's file system whatever the
# default config.yml says, and leaves that file alone (other ports' runners share it).
# Kept as a safety net: the user's copy is put back when this run ends.
MAIN_CONF_SAVE="$HOME_QA/main-config.yml.save"
cp "$MAIN/config.yml" "$MAIN_CONF_SAVE"

# The app from this build; the data is the installation itself (gamedata/pc).
rm -rf "$APP"
mkdir -p "$APP" "$DATA"
(cd "$APP" && unzip -q -o "$BUILD/punisher.vpk") || exit 1
G=$(cd "$ROOT/gamedata/pc" && pwd -P)
LAYOUT=${LAYOUT:-link}
rm -rf "$DATA/pc" "$DATA/pun.exe" "$DATA/dvd_pc" "$DATA/profiles" "$FS/ux0/data/The Punisher"
mk_pc() {   # mk_pc <dir>: a real folder with links to the install's read-only parts, a copy of the profiles
    mkdir -p "$1"
    ln -s "$G/pun.exe" "$1/pun.exe"
    cp -R "$G/profiles" "$1/profiles"
}
case "$LAYOUT" in
link) ln -sfn "$G" "$DATA/pc" ;;
ok) mk_pc "$DATA/pc"; ln -s "$G/dvd_pc" "$DATA/pc/dvd_pc" ;;
nopc) mk_pc "$DATA"; ln -s "$G/dvd_pc" "$DATA/dvd_pc" ;;
thepunisher) mk_pc "$FS/ux0/data/The Punisher/pc"; ln -s "$G/dvd_pc" "$FS/ux0/data/The Punisher/pc/dvd_pc" ;;
flat)
    mk_pc "$DATA/pc"; mkdir "$DATA/pc/dvd_pc"
    for f in "$G"/dvd_pc/data/*; do ln -s "$f" "$DATA/pc/dvd_pc/$(basename "$f")"; done ;;
partial)
    mk_pc "$DATA/pc"; mkdir -p "$DATA/pc/dvd_pc/data"
    for f in misc.vpp misc_pc.vpp audio.vpp; do ln -s "$G/dvd_pc/data/$f" "$DATA/pc/dvd_pc/data/$f"; done ;;
empty) ;;
*) echo "unknown LAYOUT=$LAYOUT" >&2; exit 1 ;;
esac
printf '%s' "$SCRIPT" > "$DATA/input.txt"
rm -f "$DATA/shot_now.txt" "$DATA/punisher.log" "$DATA/profile.txt" "$DATA/punisher.cfg" "$DATA/input_more.txt" "$DATA/qa_autoplay.txt"
[ -n "${QA_FILE:-}" ] && cp "$QA_FILE" "$DATA/qa_autoplay.txt"
[ "${MORE:-}" = 1 ] && : > "$DATA/input_more.txt"
CFG=${CFG-$(printf 'front_touch=0\nrear_touch=0')}
if [ -n "$CFG" ]; then printf '%s\n' "$CFG" > "$DATA/punisher.cfg"; fi
# Vita3K draws the first shots after a load wrong with the resident vertex ranges
# (docs/VITA_PERF.md): held off after loads unless CFG says otherwise.
grep -q '^gpu_vb_settle=' "$DATA/punisher.cfg" 2>/dev/null || echo gpu_vb_settle=1 >> "$DATA/punisher.cfg"
mkdir -p "$OUT"
touch "$OUT"

stop() {
    pkill -9 -f "$MATCH" 2>/dev/null
    sleep 1
    cp "$MAIN_CONF_SAVE" "$MAIN/config.yml"
    rm -f "$DATA/input.txt" "$DATA/shot_now.txt" "$DATA/input_more.txt" "$DATA/qa_autoplay.txt"
}
trap 'stop; exit 1' INT TERM

WINID_BIN=${TMPDIR:-/tmp}/pun_window_id
[ "$WINID_BIN" -nt "$ROOT/tools/window_id.swift" ] || swiftc -O "$ROOT/tools/window_id.swift" -o "$WINID_BIN" || exit 1

(VITA3K_PREF_PATH="$FS/" VITA3K_CPU_MHZ=${MHZ:-444} VITA3K_CORES=${CORES:-} "$VITA3K" -c "$CONF" -w -r PUNR00001 > "$LOG" 2>&1 &)
started=0
while [ $started -lt 30 ] && ! pgrep -f "$MATCH" > /dev/null; do
    sleep 1
    started=$((started + 1))
done
shots=0
msg_shot=0
waited=0
while [ $waited -lt $((TIMEOUT * 2)) ] && pgrep -f "$MATCH" > /dev/null; do
    if [ -s "$DATA/shot_now.txt" ]; then
        name=$(cat "$DATA/shot_now.txt")
        rm -f "$DATA/shot_now.txt"
        pid=$(pgrep -f "$MATCH" | head -n 1)
        win=$("$WINID_BIN" "$pid" "(PUNR00001)" | head -n 1)
        if [ -n "$win" ] && screencapture -x -o -l "$win" "$OUT/$name.png"; then
            shots=$((shots + 1))
            echo "shot $name"
        else
            echo "shot $name: no Vita3K window" >&2
        fi
    fi
    # An install message (main.c): the game waits for a button; its screen is the shot.
    if [ "$msg_shot" = 0 ] && grep -aq "install: showing the message" "$DATA/punisher.log" 2>/dev/null; then
        sleep 4
        pid=$(pgrep -f "$MATCH" | head -n 1)
        win=$("$WINID_BIN" "$pid" "(PUNR00001)" | head -n 1)
        if [ -n "$win" ] && screencapture -x -o -l "$win" "$OUT/message.png"; then echo "shot message"; shots=$((shots + 1)); fi
        if [ "${PRESS:-}" = 1 ]; then
            PK=${TMPDIR:-/tmp}/pun_post_key
            [ "$PK" -nt "$ROOT/tools/post_key.swift" ] || swiftc -O "$ROOT/tools/post_key.swift" -o "$PK" || exit 1
            t0=$(date +%s); "$PK" "$pid" 7 200
            while ! grep -aq "install: closing the game" "$DATA/punisher.log" 2>/dev/null && [ $(( $(date +%s) - t0 )) -lt 60 ]; do sleep 0.2; done
            echo "press: Cross -> $(grep -aq 'install: closing the game' "$DATA/punisher.log" && echo closed || echo NOT closed) after $(( $(date +%s) - t0 )) s"
        fi
        break
    fi
    # The game exits at "quit" but Vita3K stays open: its log says so.
    if grep -aq "\[input\] quit" "$DATA/punisher.log" 2>/dev/null; then
        break
    fi
    sleep 0.5
    waited=$((waited + 1))
    # Watchdog (every ~10 s): the game's log not written for 2 min, or Vita3K's stdout past 1 GB (a game in a
    # loop of invalid reads writes tens of GB): stop this tree's Vita3K (MATCH is its config path) and drop
    # the stdout.
    if [ $((waited % 20)) = 0 ] && [ $waited -gt 120 ]; then
        now=$(date +%s); mt=$(stat -f %m "$DATA/punisher.log" 2>/dev/null || echo "$now")
        if [ $((now - mt)) -gt 120 ] || [ "$(stat -f %z "$LOG" 2>/dev/null || echo 0)" -gt 1000000000 ]; then
            echo "qa_vita3k: watchdog: the game's log stopped or Vita3K's stdout is huge: stopping it" >&2
            # What every thread is doing (Vita3K names the host threads after the guest's): kept with the run.
            for p in $(pgrep -f "$MATCH" | head -1); do sample "$p" 3 -file "$OUT/stall_sample.txt" >/dev/null 2>&1; done
            break
        fi
    fi
done
stop
[ "$(stat -f %z "$LOG" 2>/dev/null || echo 0)" -gt 1000000000 ] && : > "$LOG"
if [ -s "$DATA/profile.txt" ]; then   # (removed before the run: this run's)
    cp "$DATA/profile.txt" "$OUT/profile.txt"
    echo "profile: $OUT/profile.txt"
fi
cp "$DATA/punisher.log" "$OUT/punisher.log" 2>/dev/null
echo "$shots screenshot(s) in $OUT; log: $OUT/punisher.log"
