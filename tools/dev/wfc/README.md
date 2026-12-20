# WFC stage-margin experiment (offline)

Goal: test whether Wave Function Collapse can fill the area outside a stage's
rectangle (what widescreen shows past the level edges) with tiles that follow
that stage's own rules.

1. `dump_stages.sh OUTDIR` boots each world/area headless and dumps WRAM/VRAM/CGRAM.
2. `wfc.py ROM OUTDIR/l0_0 RESULTS --margin 12` reads the stage's full metatile map
   from WRAM (`stage_extract.py`: block table `$7F:FC00`, 16x16 metatiles a block,
   metatile -> 4 tile words in the bank at layer record `+$4C` (`$0B` or `$0E`), tiles from the VRAM dump), learns every
   NxN window (overlapping model, N=3 by default) and fills a margin around the
   stage, keeping the stage's cells fixed.

Rules used:
- The table has a 1-block border: the stage's (0,0) is table row 1, column 1 (derived from the trackers).
- Only the visible area is kept (`$1D82`+256 x `$1D84`+224); fixed border rows above and below, so the
  top/bottom rows are learned as edges (the cloud floor has to continue).
- Metatiles `>= $7F00` are interactive (blocks, fruit, chests): patterns with them are dropped (`--ban-from`).
- Each side learns only from the `--local` (48) stage columns next to it, whole stage as fallback.
- BG2 (parallax) repeats every 32 columns, so it needs no WFC.

The stage edges often have no exact continuation anywhere in the stage, so the
windows touching the edge are relaxed one by one: a window starts exact (or best fit), and only the
windows next to where propagation dies get +1 tolerance (fixed cells a pattern may disagree with).
N drops to 2 if needed. The relaxed seam is
the weakest part of the output.

Output per stage: `_original.png`, `_wfc.png`, `_wfc_marked.png` (generated cells
tinted) and `_wfc.tmx` + `_tiles.png` (Tiled map, layers `stage` and `generated`,
each tile carries its metatile id as a property).

Needs numpy and Pillow (run without `-I`). `results/extracted/` has every dumped stage (BG1/BG2), `results/wfc/` the WFC runs.
