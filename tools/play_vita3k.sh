#!/bin/sh
# Plays the Vita build in Vita3K with the emulated CPU at the console's clock:
# installs build-vita/punisher.vpk (tools/install_vita3k.sh) and starts it.
#
# usage: tools/play_vita3k.sh [MHz]       (default 444; 333 is the console's default clock)
# env:   BUILD    Vita build directory (default build-vita; build-vita-prof writes
#                 ux0:data/punisher/profile.txt)
#        VITA3K   Vita3K binary (default the local source build)
#        NOINSTALL=1  start what is installed
set -e
ROOT=$(cd "$(dirname "$0")/.." && pwd)
MHZ=${1:-444}
BUILD=${BUILD:-$ROOT/build-vita}
VITA3K=${VITA3K:-$HOME/Documents/workspace/games/Vita3K/build/macos-ninja/bin/Release/Vita3K.app/Contents/MacOS/Vita3K}
[ -x "$VITA3K" ] || { echo "no Vita3K at $VITA3K" >&2; exit 1; }
if [ "${NOINSTALL:-0}" != 1 ]; then
    [ -f "$BUILD/punisher.vpk" ] || { echo "no $BUILD/punisher.vpk; build first" >&2; exit 1; }
    # tools/install_vita3k.sh installs build-vita; another BUILD gets its eboot on top.
    APP=$("$ROOT/tools/install_vita3k.sh" | sed -n 's/^installed: \(.*\) (log.*/\1/p')
    if [ "$BUILD" != "$ROOT/build-vita" ]; then
        unzip -p "$BUILD/punisher.vpk" eboot.bin > "$APP/eboot.bin"
    fi
    echo "installed $BUILD/punisher.vpk"
fi
echo "Vita3K, CPU at $MHZ MHz (log: ux0:data/punisher/punisher.log)"
VITA3K_CPU_MHZ=$MHZ exec "$VITA3K" -r PUNR00001
