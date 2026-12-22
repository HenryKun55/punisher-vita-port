#!/bin/sh
# Installs build-vita/punisher.vpk into Vita3K (macOS) and links the game data:
# ux0:app/PUNR00001 and ux0:data/punisher/pc -> gamedata/pc. Run from the repo root.
# The file system is Vita3K's pref-path (config.yml), or VITA3K_FS (its ux0's parent).
set -e
CONF="$HOME/Library/Application Support/Vita3K/Vita3K/config.yml"
PREF=$(sed -n 's/^pref-path: *//p' "$CONF" 2>/dev/null)
FS="${VITA3K_FS:-${PREF:-$HOME/Library/Application Support/Vita3K/Vita3K/}fs}/ux0"
case "$PREF" in */fs/ux0/../) FS="${VITA3K_FS:-${PREF%/ux0/../}}/ux0" ;; esac
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
GAME=$(cd "$ROOT/gamedata/pc" && pwd -P)   # the real installation (Vita3K follows a direct link)
rm -rf "$FS/app/PUNR00001"
mkdir -p "$FS/app/PUNR00001" "$FS/data/punisher"
(cd "$FS/app/PUNR00001" && unzip -q -o "$ROOT/build-vita/punisher.vpk")
ln -sfn "$GAME" "$FS/data/punisher/pc"
echo "installed: $FS/app/PUNR00001 (log: $FS/data/punisher/punisher.log)"
