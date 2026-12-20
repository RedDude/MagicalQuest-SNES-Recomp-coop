#!/usr/bin/env bash
# Dump WRAM/VRAM/CGRAM of each stage start, headless, for wfc.py.
#   tools/dev/wfc/dump_stages.sh OUTDIR [WORLDS] [AREAS]   (defaults 0-5, 0-3)
# Writes OUTDIR/l<w>_<a>.* (see docs/COOP_RE_NOTES.md "Tools").
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../../.." && pwd)"
OUT="${1:?outdir}"; WS="${2:-0 1 2 3 4 5}"; AS="${3:-0 1 2 3}"
mkdir -p "$OUT"; OUT="$(cd "$OUT" && pwd)"
for w in $WS; do for a in $AS; do
  printf 'turbo on\nwait 540\ndump l%s_%s\nquit\n' $w $a > "$OUT/_s.txt"
  SNESRECOMP_DUMP_DIR="$OUT" MQ_WS=0 timeout 60 "$ROOT/tools/dev/start_level.sh" $w $a 1p 0 -- --script "$OUT/_s.txt" >/dev/null 2>&1 || true
  rm -f "$OUT/l${w}_${a}.apu.tsv"
  echo "l${w}_${a}: $( [ -f "$OUT/l${w}_${a}.wram.bin" ] && echo ok || echo missing)"
done; done
