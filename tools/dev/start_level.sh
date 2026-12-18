#!/usr/bin/env bash
# Boot straight into a level (skips logos, title and story intro).
#
#   tools/dev/start_level.sh WORLD AREA [1p|2p] [COSTUME] [-- extra host args]
#
# WORLD/AREA are 0-based ($02AB/$02AC): "2 1" = Fire Grotto 3-1.
# COSTUME: 0 normal, 1-3 the other outfits ($02B3).
# The clock is frozen (MQ_FREEZE_TIMER=1); set MQ_FREEZE_TIMER=0 to keep it.
# Both are dev env vars implemented in src/main.c; this only sets them.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
WORLD="${1:?world}"; AREA="${2:?area}"; MODE="${3:-2p}"; COSTUME="${4:-0}"
shift $(( $# < 4 ? $# : 4 )); [ "${1:-}" = "--" ] && shift
w() { command -v cygpath >/dev/null && cygpath -m "$1" || echo "$1"; }
ROM="$ROOT/Magical Quest Starring Mickey Mouse, The (USA) (Rev 1)/Magical Quest Starring Mickey Mouse, The (USA) (Rev 1).sfc"
cd "$ROOT/build"
MQ_START_LEVEL="$WORLD:$AREA:$MODE:$COSTUME" MQ_FREEZE_TIMER="${MQ_FREEZE_TIMER:-1}" \
  ./MagicalQuestStarringMickeyMouseTheSNESRecomp.exe --no-launcher --rom "$(w "$ROM")" "$@"
