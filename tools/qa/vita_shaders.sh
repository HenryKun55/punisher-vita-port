#!/bin/bash
# The ffp programs vitaGL compiles at run time (shark, 100-1900 ms each the first time),
# made beforehand: run the game in Vita3K with an empty cache, every mission's script and the
# menus, and pack what vitaGL wrote into the package (platform/vita/shaders, read from
# app0:shaders when ux0:data/punisher/shaders does not have a program).
#
#   tools/qa/vita_shaders.sh collect [missions...]   empty the QA cache, run the missions (default 0-15)
#   tools/qa/vita_shaders.sh pack                    QA cache -> platform/vita/shaders (replaces it)
#   tools/qa/vita_shaders.sh count                   the programs in the QA cache and in the package folder
#
# Each run takes /tmp/pun-vita3k.lock (one game run at a time on this machine) and releases it.
# The folder's name (v29-<hash>) is the hash of vitaGL's ffp sources (tools/vitagl/*.patch):
# a package built with other sources never reads these. Run collect again after a change.
set -u
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
CACHE=$ROOT/build-vita3k-qa/fs/ux0/data/punisher/shaders
PKG=$ROOT/platform/vita/shaders
OUT=${OUT:-$ROOT/build-vita/qa_shaders}
cmd=${1:-count}; shift || true
case $cmd in
collect)
    M=${*:-0 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15}
    rm -rf "$CACHE"; mkdir -p "$OUT/tmp"   # TMPDIR: Vita3K's stdout file is not shared with other trees
    for m in $M; do
        until mkdir /tmp/pun-vita3k.lock 2>/dev/null; do sleep 10; done
        trap 'rmdir /tmp/pun-vita3k.lock 2>/dev/null' EXIT
        TMPDIR="$OUT/tmp" MHZ=${MHZ:-444} CORES=${CORES:-8} MENU_WAIT=${MENU_WAIT:-20000} TIMEOUT=${TIMEOUT:-1500} \
            nice -n 15 "$ROOT/tools/qa/vita_mission.sh" "$m" "$OUT/m$m" > "$OUT/m$m.out" 2>&1
        cp "$ROOT/build-vita3k-qa/fs/ux0/data/punisher/punisher.log" "$OUT/m$m.log" 2>/dev/null
        rmdir /tmp/pun-vita3k.lock; trap - EXIT
        echo "mission $m: $(find "$CACHE" -name '*.gxp' 2>/dev/null | wc -l | tr -d ' ') programs so far"
    done ;;
pack)
    [ -d "$CACHE" ] || { echo "no cache at $CACHE: run collect" >&2; exit 1; }
    rm -rf "$PKG"; mkdir -p "$PKG"
    cp -R "$CACHE"/v*-* "$PKG"/
    find "$PKG" ! -name '*.gxp' -type f -delete
    echo "packed $(find "$PKG" -name '*.gxp' | wc -l | tr -d ' ') programs, $(du -sk "$PKG" | cut -f1) KiB" ;;
count)
    echo "QA cache:   $(find "$CACHE" -name '*.gxp' 2>/dev/null | wc -l | tr -d ' ') programs"
    echo "package:    $(find "$PKG" -name '*.gxp' 2>/dev/null | wc -l | tr -d ' ') programs" ;;
*) echo "usage: $0 collect [missions...] | pack | count" >&2; exit 2 ;;
esac
