#!/bin/sh
# Puts one variant's art into platform/vita/art_local (git-ignored), which the Vita build packs
# into the vpk in place of the drawn placeholders (docs/VITA_ART.md).
#
# usage: tools/art/install_art.sh <variant dir>      e.g. /tmp/art_variants/A_poster
#        (the folder made by tools/art/make_variants.py, holding art_local/, or art_local itself)
# Then rebuild: cmake -S . -B build-vita ... && nice -n 15 cmake --build build-vita -j 6
set -e
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
SRC=${1:?usage: tools/art/install_art.sh <variant dir>}
[ -d "$SRC/art_local" ] && SRC="$SRC/art_local"
for f in sce_sys/icon0.png sce_sys/pic0.png sce_sys/livearea/contents/bg.png sce_sys/livearea/contents/startup.png; do
    [ -f "$SRC/$f" ] || { echo "missing $SRC/$f" >&2; exit 1; }
done
DST="$ROOT/platform/vita/art_local"
rm -rf "$DST"
mkdir -p "$DST"
cp -R "$SRC/sce_sys" "$DST/"
[ -d "$SRC/splash" ] && cp -R "$SRC/splash" "$DST/"
echo "installed $SRC -> $DST"
# CMake copies art_local at configure time: make sure the next build reconfigures and repacks.
for b in "$ROOT"/build-vita*; do
    [ -f "$b/CMakeCache.txt" ] && touch "$ROOT/CMakeLists.txt" && rm -f "$b/punisher.vpk" && echo "next build of $b repacks the vpk"
done
exit 0
