#!/usr/bin/env bash
# Run the game in turbo, press Start, pick 2P GAME, skip the cutscenes and the
# map up to the first level's READY, then hand control over.
#
#   tools/dev/boot_2p.sh [--keep-turbo] [-- extra host args]
#
# --keep-turbo leaves turbo on after the menu (default: turns it off).
# Set SDL_VIDEODRIVER=dummy for a headless run (add a "quit" via your own script).
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
SCRIPT="$ROOT/tools/dev/boot_2p.txt"
if [ "${1:-}" = "--keep-turbo" ]; then
  shift
  TMP="$(mktemp)"; trap 'rm -f "$TMP"' EXIT
  grep -v '^turbo off' "$SCRIPT" > "$TMP"; SCRIPT="$TMP"
fi
[ "${1:-}" = "--" ] && shift
w() { command -v cygpath >/dev/null && cygpath -m "$1" || echo "$1"; }
ROM="$ROOT/Magical Quest Starring Mickey Mouse, The (USA) (Rev 1)/Magical Quest Starring Mickey Mouse, The (USA) (Rev 1).sfc"
cd "$ROOT/build"
./MagicalQuestStarringMickeyMouseTheSNESRecomp.exe --no-launcher --rom "$(w "$ROM")" \
  --script "$(w "$SCRIPT")" "$@"
