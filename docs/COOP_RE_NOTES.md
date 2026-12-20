# Magical Quest (SNES, USA Rev 1): reverse-engineering notes

These are the findings behind the co-op mod work, as of 2026-12-14. All addresses are for the USA Rev 1 ROM, which is LoROM with SHA-256 in `rom_identity.txt`. RAM addresses are WRAM in bank $7E. The named constants are in `src/variables.h`.

Status labels:
- **Confirmed**: seen in a run (screenshot or RAM dump).
- **Code**: read from the disassembly only.
- **External**: from published cheat codes.

## Tools

| Tool | Use |
|---|---|
| `tools/dev/start_level.sh W A [1p\|2p] [costume] [-- host args]` | Boots straight into a level with the clock frozen. |
| `MQ_START_LEVEL="w:a[:1p\|2p][:costume]"` | Environment variable behind the script above (`src/main.c`). |
| `MQ_FREEZE_TIMER=1` | Stops the level clock (`src/main.c`). |
| `--script file.txt` (host) | Headless input scripts. Commands: `press`, `wait`, `poke`, `pokefor`, `forcepoke`, `until`, `dump`, `turbo`, `quit`. P2 buttons are written `p2:right`. The grammar is in `snesrecomp/runner/src/desktop/host_main.c` above `LoadScript`. |
| `SNESRECOMP_DUMP_DIR=dir` | Where `dump <tag>` writes `<tag>.wram.bin`, `.oam.bin`, `.vram.bin`, `.cgram.bin` and `.fb.bmp`. |
| `tools/dev/re/dis65.py BB:AAAA N [m x]` | 65816 disassembler for the ROM. Tracks M/X flags through REP/SEP only. Data shows up as code. |
| `tools/dev/re/scan.py ROM LO HI` | Lists every absolute-operand instruction that references $LO–$HI. It is a raw byte scan, so some hits are false positives. |
| `tools/dev/re/sheet.py dumpdir out.png` | Makes a contact sheet of the dump screenshots. Needs Pillow, so run it without `-I`. |

Headless example (about 3 seconds):

```sh
printf 'turbo on\nwait 540\ndump a\npress right 30\ndump b\nquit\n' > s.txt
SNESRECOMP_DUMP_DIR=out tools/dev/start_level.sh 0 0 2p 0 -- --script "$PWD/s.txt"
```

Execution model: only `I_RESET` ($00:8008) and `I_NMI` ($00:8105) are compiled to native code. Everything else runs in the interpreter, so a patch to the in-memory ROM applies to all code except those two functions.

## Controllers (Confirmed and Code)

The routine at `$01:BBE4` waits for auto-joypad and then, for both pads:
- copies `$4218+X` into `$02C8+X` (held);
- writes newly pressed buttons into `$02CC+X`.

| Address | Meaning |
|---|---|
| $02C8/9 | P1 held |
| $02CA/B | P2 held |
| $02CC/D | P1 pressed |
| $02CE/F | P2 pressed |

`$01:BC01` then copies the pad selected by **`$0289`** (the active player) into the variables that gameplay reads:
- `$02D0`: held (word)
- `$02D2`: pressed (word)
- `$02D4`/`$02D5`/`$02D6`: action-held flags, set from the button masks `$02A2`/`$02A4`/`$02A6`
- `$02D7`/`$02D8`/`$02D9`: action-pressed flags

Gameplay reads only `$02D0`–`$02D9`. Its readers are mostly in bank 01 at $D0xx–$EDxx.

`$01:BB6B` is the demo path (`$028A` = 2). It replays input from `$1F:C100` and does not read the pads.

## Stock 2P mode: alternating, not co-op (Confirmed and Code)

| Address | Meaning |
|---|---|
| $0288 | 2P game flag, set by the title menu at `$00:9B67` |
| $0289 | Whose turn it is (0/1) |
| $0372 | Lives. Decremented on death at `$01:DF90`. |

On a death with `$0288` set:
1. `$0289` is flipped (EOR #1).
2. `JSL $01:8DFE` swaps the per-player state: `$02A8–$02C7` ↔ `$7EC400` and `$0362–$0377` ↔ `$7EC480`.
3. The level restarts.

`$00:9BAD` handles game over for one player: it swaps to the other player and clears `$0288`. `$01:C996` is another swap site, probably level clear or a related transition.

## Per-player and level state

| Address | Meaning | Status |
|---|---|---|
| $02AB | World, 0-based (0 = stage 1 Treetops, 2 = stage 3 Fire Grotto) | Confirmed |
| $02AC | Area within the world, 0-based (world 0: 0 = 1-1, 1 = 1-2) | Confirmed |
| $02B3 | Current costume (0 normal, 1–3 outfits) | Code (demo table) |
| $02C0–$02C3 | Costumes owned | External (PAR 7E02C1–C3) and Code |
| $02B0 | Max hearts | External |
| $02B1 | Energy | External |
| $02B7 | Magic | External |
| $02B9 | Water | External |
| $0372 | Lives | Confirmed |
| $035D–$035F | Clock digits (hundreds, tens, ones) | Confirmed |
| $0360 | Clock sub-counter. Reloaded with $40; the clock loses one second when it reaches 0 (`$01:88B8`). | Confirmed |
| $04AD, $04B6 | Unclear. External codes call them "moon jump" and "hyper Mickey", so they are probably in the player object. | External |

Tested level boots:
- `0 0` = 1-1, `0 1` = 1-2, `2 1` = 3-1, `3 0` = 4-1, `4 0` = 5-1.
- `1 0` starts with the clock at 0 and `5 0` is a night scene. Both may be special areas. Not explored.

## Objects and the player (Code and Confirmed, 2026-12-14)

- Level frame routine: `$01:84D7`, run from the level loop at `$01:8471`. It calls `$01:91A6` (clears the sprite buffer), then `JSL $03:9100` at `$01:84E4` (the object loop), then the costume, enemy and camera work, and finally `$01:910E`/`$01:91CE` (sprite build).
- Object loop `$03:9100`: D = `$0490`, then `+$50` per slot up to `$07B0` (10 slots). `$0286` counts down the slots in a pass and `$0287` is the slot index.
- Each object is a coroutine. `+0` is its state (0 empty). `+2..+5` is the saved P/PC/PB, resumed with RTI. `+6` is its type, dispatched through `$03:87BA` or `$03:88BA`. Objects yield with `BRK #$00`, so the host's `[brk] architectural BRK` warnings during play are normal.
- Mickey is slot 0 and resumes in bank 01, at `$01:C8xx`–`$01:D1xx`. His code mixes D-relative and absolute addressing (about 94 absolute `$049C` references), so it only works in slot 0.
- Player fields: X `$049C` (fraction `$049B`), Y `$049F` (fraction `$049E`), Y velocity `$04AE`, animation `$04B6`/`$04B8`. The level-start code at `$01:8471` copies the position into the camera at `$197D`/`$197F`.
- Sprite: drawn after the loop from slot 0, with one dynamic tile upload, so a second player record is not drawn.

### Co-op prototype (src/coop.c, `MQ_COOP=1`)
- `$01:84E4` becomes `JSL $06:E170`. The stub at `$06:E170`–`$06:E18E` runs one pass of the loop on slot 0 (entering at `$03:9109` with `$0286` = 1), then `JML $03:9100` for the normal pass.
- C pre-opcode hooks at `$06:E170` and `$06:E175` swap the P2 record (`$7F:F810`, `$50` bytes) into slot 0 and load pad 2 into `$02D0`–`$02D9`, then undo both. `$7F:F800` = 1 while P2 exists. `$7F:F800`–`$7F:F8FF` is unused by the game.
- Result: P2 walks, jumps and lands on his own using the game's physics and collision. **Not drawn yet.**
- Globals the P2 pass writes (`MQ_COOP_TRACE=1`): `$0411`–`$041E`, `$17F0`–`$17F6`, `$195B`–`$199x`, `$1D86`, `$0308`, `$030F`, `$033B`, `$037E`, `$0386`, `$03EF`, `$03FA`, `$040F`. They are mostly camera or scroll, and P1's pass rewrites them. Next: decide which ones are per-player.

### Drawing and P2 skins (2026-12-14)
- Sprite build: `$01:910E` makes draw lists for slots 1–30 (the object table is really 32 slots, `$0490`–`$0E8F`; the loop only stops at `$07B0` when `$0384` is set). `$01:91CE` writes the sprite buffer `$7E:FA80` (index `$0408`, high table `$FC80`). The player is drawn at `$01:920A`–`$921C`: if `$0490` is not 0 and `$0498` bit 3 is set, it runs the generic drawer `$01:9289` with D=`$0490`.
- Metasprite (at `+$22`, bank `$7E`): count byte, then 8-byte pieces `{x right-facing, x left-facing, y, attr}` (16-bit, relative to `+$0C`/`+$0F`); attr bit 12 = large 16x16, else 8x8 (OBSEL=3). The native skin anchors on the pieces' bottom and horizontal centre, because `+$0F` is not the feet.
- Drawer fields: `+$22` metasprite pointer (DB=`$7E`), `+$2B` tile base and palette, `+$08` priority, `+$15` bit 0 = facing left (flipped path). Camera origin: `$1DB5`/`$1DB9` (from `$1AF1`/`$1AF5`).
- **Mickey's animation frames (91):** `+$27` = frame number, set at `$01:90F7` from the anim script (WRAM `$B000`). Metasprite = `$7E:2000 + word[$2000 + n*2]` (copied from ROM `$04:8116`). Tile uploads: list pointer = word `$00:8822 + n*2`; list = `{src16, bank, size16}` then (`{destdelta16, src16, bank, size16}`)* and `$FF`, DMA to VRAM word `$6000 + tilebase*16` (built at `$01:9408`). `tools/dev/re/mickey_frames.py ROM wram.bin cgram.bin out.png` renders all 91 frames.
- The GBA Minnie sheet has the same 91 frames in the same order, so the skin uses `map = frame` (sheet frame = `+$27`), not the action state.
- **Costumes:** the four frame sets sit back to back at `$7E:2000`; record `+$31` is the set base (normal `$0000` 91 frames, magician `$1771` 48, firefighter `$2461` 45, climber `$3130` 96) and `+$24` the anim script base. The metasprite pointer is `$2000 + +$31 + word[$2000 + +$31 + n*2]`. Tile tables per costume: word `$00:8806 + costume*2` (`$8822`, `$8BC8`, `$8DEE`, `$906A`). Render: `mickey_frames.py ROM wram cgram out.png 8bc8 1771`. The GBA costume sheets use the same order, so `skin.ini` maps them 1:1 with `sheet.1`/`.2`/`.3`; `coop.c` picks the sheet from P2's `+$31`.
- Player record: `+$2D` action state (`00` idle, `04` walk, `0C` rising, `0E` falling; also seen `10`, `32`, `5A`), `+$27`/`+$28` animation frame.
- Player tiles: tiles `$00`–`$1F` (OBSEL=3, VRAM word `$6000`), uploaded from the requests at `$040F`–`$041F`, palette 0. No sprite VRAM is reliably free: tiles `$20`–`$5F` hold costume effects and `$100`–`$1BF` hold enemies, depending on the level.
- So P2 is drawn **natively** (`src/coop_skin.c`, `draw_frame`) from a PNG sheet chosen by `+$2D`, and the game's sprite pass for P2 is skipped. The co-op hook also restores `$040F`–`$041F` after P2's pass, otherwise P2's tile upload replaces P1's tiles.
- Without a skin, P2 goes through the game's drawer (hook at `$01:921F` with a redirect to `$01:920A`), but he shares P1's tiles and so shows P1's frame.
- Dev: `MQ_COOP_SKIN=<dir>` (skin.ini + sheet; example `mods/preloaded/packages/mq.coop/1.0.0/skins/minnie/`, the default; co-op is the `mq.coop` mod, `MQ_COOP=0/1` overrides), `MQ_COOP_SHOT_DIR=<dir>` saves every 30th composed frame (the `dump` command saves only the raw PPU frame).

## Task scheduler and boot (Code, used successfully)

The game runs cooperative tasks.
- Scheduler loop: `$01:BACA`.
- Task slots: `$0056 + n*$18` (`+0` state, `+2` saved SP, `+6` task id). A state of 4 or more means runnable; `$0C` means new.
- `$027F`: number of slots.
- `$0281`: set by NMI. The scan restarts if it is set.
- `JSL $01:BB1F`: creates task A in slot Y.
- `$01:9547`: replaces the main task (slot 0) with task A. This is how the game changes mode, using `LDA #id / JML $019547`.
- New tasks start through `JMP ($0043)` at `$0E:FDFD`. The jump table is at `$0E:FE00 + id` and each entry is a `JML`.

Known task ids:

| Id | Entry | What it is |
|---|---|---|
| $00 | $01:8000 | Boot. Init runs up to $804B, then logos and title. |
| $BC | | Started from the menu: story intro, then the map. |
| $08 | | Screen fade, in slot $18. |
| $0C | | Logo, in slot $18. |

The demo setup at `$01:80B9`:
1. Reads its values from the table at `$00:B782`, indexed by `$0298`.
2. Sets world, area, costume and owned costumes.
3. `JMP $01:814B`, which runs `JSR $8154` (new-game init: lives = 2), then `JSR $8167`, then `JMP $8345` (level start).

`MQ_START_LEVEL` puts `JML $06:E120` at `$01:804B`. The stub at `$06:E120` sits in $FF padding (177 bytes free at $06:E11F). It does the same setup as the demo but as a real game (`$028A` = 0) and then does `JML $01:814B`.

## Known problems

- **Loading a save state freezes the game.** After a load, the scheduler keeps looping, but task 0 is never dispatched: `$0284` never increments, and the only RAM that changes is `$0281`/`$0285`. One cause is in the beam driver: `s_resume_pc` (in `beam_frame_driver.c`) is not part of the snapshot. Restoring the bridge state (`interp_bridge_rb_state_*`) through `state_save_extra`/`state_load_extra`, plus a resync in the driver, was not enough. This was shelved, and all of that work was reverted. It also affects save states made from the in-game menu.
- In the RE build, a `[brk] architectural BR...` line appeared once on stderr. Not investigated.

## Coins, hearts and costume per player (2026-12-14)

- **Coins**: `$02A8`–`$02AA` = hundreds/tens/ones digits, capped at 999 by `$02:FD1F` (add 1, JSL `$02:FD1D`) and `$01:AF32` (bonus from `$01:BCDA`). `$02:FD07` = carry if coins >= price (`$1A`/`$1B`/`$1C`), `$02:FD8B` subtracts the price, `$02:FD67` subtracts 1. HUD digits: BG buffer `$7E:D8D4/D6/D8` (`$2800+digit`, `$2820` blank), redrawn when `$037B` is set (`$01:FACE`); `$7E:D8D0/D2` are free cells.
- `src/coins.c` (`MQ_COIN_LIMIT=0`, on by default with `MQ_COOP=1`) adds a thousands counter at `$7F:F8F0` (0–99, so max 99,999), redoes those routines in C hooks and draws the two extra digits. `$7F:F8F1` holds the other player's count across the alternating-2P swap (`$01:8DFE`).
- **Status block** `$02B0`–`$02B9`: B0 max hearts, B1 hearts, B2/B3 previous/current costume, B4 costume the body wears, B7/B8 magic, B9 water. The player code at `$01:E4DE` transforms the body when B3 != B4 (`$01:C6EA` points the record's resume PC at `$01:DB68`; that sequence freezes the other tasks through `$027F`=1 and reads B3 at `$01:DBD8`).
- Co-op gives P2 his own copy (`$7F:F8E0`, 10 bytes), swapped in for his pass. P2 cycles owned costumes with L/R on pad 2. P2's hearts are shown in the co-op HUD. Owned costumes and coins are shared.
- The in-level costume selector for P1 is `$01:F66B`–`$01:F7BB` (L/R on `$02D2`, then confirm; working byte `$0332`, owned count `$0335`/`$0336`). Poking `$02C0`–`$02C3` without also raising `$0335` makes the game auto-equip the "new" costume.
- **HUD** (BG buffer `$7E:D800`, `$40` bytes a row, tile `$0020` = empty): row 1 `$D840`, row 2 `$D880`, row 3 `$D8C0`, row 4 `$D900`. Coin icon at columns 10–11, coin digits at row 3 columns 10–12. The clock frame and digits are at columns 13–17 (rows 1–4), Mickey's face at 18–19 (rows 1–2), "x" + lives at 20–21 (row 2) and a heart at 18 (row 3). `$03F0` is incremented to request an upload. In co-op, `MickeyCoopHudFrame` (`src/coop.c`, called every frame) rebuilds rows 1–4: P1 at columns 1–4 (the costume bar's round frame `$66/$67/$76/$65` with the costume icon), hearts and "x lives" at 5–9, the coin icon and count at 13–17, P2 the same at 22–30 (lives in pink, palette 2). Scores and the clock are hidden. Costume icons (BG3, always in VRAM): normal = face `$6C`, magician `$80` (palette 5), firefighter `$82` (palette 1), climber `$84` (palette 0); palette 4 = grey. The stock costume bar (rows 24–27, drawn by `$01:F82A`; P1's pick `$0332` is the icon drawn in colour outside the round frame) is read and then blanked. Hearts: `$01:F94F` draws max(`$02B0`,1) `$248F`, then `$02B1` `$248E`, 5 a row. The selector at `$01:F66B` does nothing while `$02B1` is 0. P2's normal-outfit icon is the skin's `face` PNG, drawn natively.

## Death, balloon respawn and camera (2026-12-17)

- **Hit / death** (player coroutine): `$01:DE8D` checks hearts `$02B1`; non-zero → knockback, then `$01:DEE4` ends the hit: invincibility bit record `+8` bit 4, timer `$033F` = `$BD` (ticked at `$01:E1FF`, which clears the bit), `$0344` "being hit" (blocks pause at `$01:8637`). Zero → death at `$01:DF1D`: `$F1` music stop, pose `$17`, jingle `$4F`, hop; `$DF41` INC `$1D8D`/`$1D8F` freezes the camera; 20 + 60 frames falling; `$DF65` fade; `$DF90` DEC lives, `$DF95` game over (task `$B0`), `$DF9B` 2P swap, `$DFB2` restart (task `$D4`). Game over in 2P: `$00:9BAD` swaps to the other player.
- Enemy collision tests use absolute `$0498` (slot 0), so enemies only ever hit P1's record. P2 takes no enemy damage yet.
- **Camera**: `$01:84FE` → `$01:C4C9`, once a frame after the object loop. `$1AF1`/`$1AF5` = camera X/Y (left/top edge), steered toward `$049C`/`$049F` at most 3 / 6 px a frame, clamped to `$1D82`/`$1D84`. Exits at `$C565` (or `$C4C6`). `$1D8D`/`$1D8F` != 0 freeze X/Y scrolling: boss arenas set them (`$02:91EA` once `$1AF1` reaches the arena, also `$03:CC37`, `$03:E78E`, `$03:FD61`); co-op's camera steering (`on_cam_out`) leaves `$1AF1` alone while `$1D8D` is set.
- **Enemy bump**: an enemy touching the player without hurting him (the spinning bug at the beanstalk boss) runs `$01:EAF3 JSL $03:F8DE`: record `+$1A`/`+$1C` speed = 3/`$24`, resume PC `$01:D0DC` (knock-back). Co-op skips it (`on_bump`, redirect to the RTL at `$01:EAF7`) unless the mod option `push` = `on` (`MQ_COOP_PUSH=1`).
- **Co-op (src/coop.c)**: lives are one shared pool (`$0372`). A player who dies while the partner is in play keeps the hop and fall (no music stop, jingle or camera freeze), pays one life, is parked at `$06:E1A0` (`BRK #0 : BRA`) hidden for 60 frames, then floats as a balloon (native object, `coop_skin.c`) steered by his pad. Jump/attack after 45 frames, or 360 frames, pops it: hearts refilled, coroutine sent to `$01:DEE4` (invincibility). With no lives left he stays out until the level restarts. The last player down takes the stock path in P1's pass (P2 parks and P1's coroutine is sent to `$DF65`); the 2P swaps are skipped. `$033F` is swapped per player (`$7F:F8DC`). Per-player death state: `$7F:F804` (P1) and `$7F:F8D2` (P2), 8 bytes: phase, parked, timer, balloon X, Y.
- The camera hook puts the midpoint of the living players in `$049C`/`$049F` for the follow code and restores it; while both are alive they are kept within 12 px of the screen's left and right edges.

### Round 2 (2026-12-17)
- **Sound queue**: `$01:97FC` stores A at `$030A + $0308`. `$40`–`$EF` are music (`$42` = 1-1, `$4F` = death jingle), `$F0`+ commands (`$F1` stops the music). Co-op keeps the stock music stop and jingle, remembers the last level music (`$7F:F80C`) and queues it again when the balloon appears.
- The co-op death keeps falling (`$DF5B` loop) until the player is 256 px below the camera top.
- **Enemies vs P2**: touch tests at `$03:F95D`, `$03:FADE`, `$03:FC4x`, `$02:BC4D` all compare against the hitbox `$17F0`–`$17F6`; damage (`$03:F424`) writes `$0490`/`$0498`/`$02B1`. Each object (slot run `$03:910F`→`$03:9139`) now sees the player who spawned it, or else the nearest one; when that's P2, P2's whole context is swapped into slot 0 for that turn.
- **Per-player globals** (P2's copy at `$7F:F200`): `$17F0`–`$17FF`, `$1950`–`$19AF` except `$197D`–`$1980`, `$0344`, `$02A0` (bit 2 invincible, set by the hurt code), plus `$033F`. Slot owners: `$7F:F280` (bitmask), slot snapshot `$7F:F290`. `$7F:F200`–`$F2FF` was zero in every dump and nothing in the ROM addresses it with long operands.
- **Camera**: the camera X is kept where both living players fit, moving at most 3 px a frame (no more dragging a player at the far edge).
- **Main task id** `$005C`: `$00` level, `$A0` world map (after the 2P swap or between levels), `$B0` game over, `$D4` 1P restart.
- **World map**: Mickey is the palette-4 sprites with name-table bit set (attr `$39`), tiles `$100`+`costume*$20`+`$00`-`$1F` in `$7E:FA80`: a 16x16 body plus two 8x8 pieces on top. All four costume blocks sit in VRAM at once (byte `$E000` in the dump), so poses change only through OAM. Minnie follows him along his path (ring `$7F:F2C0`) and repeats his OAM pieces (the pose he had at that ring entry, or his current pose while he stands) with tiles from `map/minnie_<costume>.png`, same layout as `map/mickey_<costume>.png` (128x16, extracted from VRAM). The old `*_sheet.png` are the GBA rips at 3x, with cells 1/2 and 4/5 swapped.
- **1P / 2P**: `$0288` = 2P mode from the title menu. Co-op (P2, HUD, map follower) runs only when it is set.
- **Camera shake**: the stock follow, fed the midpoint, alternated between two values every frame; with both players alive coop.c now aims at midpoint - 128 itself (max 3 px a frame, both kept on screen).

## Audit: who still looks only at slot 0 / P1 (2026-12-17)

`scan.py` over `$0490-$04DF` (player record), `$17F0-$17FF` (hitbox) and `$1950-$19AF` (player block) gives three groups of readers:

| Group | Where | Co-op handling |
|---|---|---|
| Player coroutine | `$01:C8xx-$F1xx` | P2 record swapped into slot 0 for his own pass |
| Enemies / platforms / helpers (`$01:A5E4-A662` direction-to-player, `$01:9DA4` push, `$01:956F` ride, `$02:`/`$03:` touch tests) | object loop, slots 1-31 | `on_slot_start`: whole P2 context swapped in when he is the owner or nearest |
| Per-frame code after the loop (`$01:84D7`) | `$854E` carried object, `$C4C9` camera, `$857A` wall, `$89B3` doors | carried object and camera: done earlier. **Wall and doors: added 2026-12-17** (`on_wall`, `on_door_call`/`on_door_done` in `coop.c`) |

Banks `$08-$1F` hits are mostly data. Bank `$00` hits (`$9C17-$9EE2`, `$AD7F-$B409`) are the world map / intro and set up the record, so they stay P1-only.
Not tested in play yet: the door pass for P2 (needs a level with a door and P2 standing on it).

### Round 3 (2026-12-17): pits, costume effects, P2 selector
- **Pit death** is a separate path: `$01:DCF6` (INC `$0344`, music stop, INC `$0378`, jingle `$4F`, hide, wait `$7E`, fade, `JMP $DF90`). It never passes `$DF1D`, so co-op used to let it end the level. `on_pit` (coop.c) now treats it like a hearts death while the partner is in play: one life, parked, balloon after 60 frames (or out with no lives). Last player down: stock path (P2's in P1's pass, as `on_fade`).
- **Transformation palettes/tiles**: `$01:DC7E` loads the body palette (`$01:AABB`, entry costume+`$0C`, 16 colours → OBJ palette 0, buffer `$7E:FE00`); `$01:DCA4` loads the effect palette (costume+`$2D` → OBJ palette 1, `$7E:FE20`) and the effect tiles (list at `$00:C6CD`/`$C6CE`, VRAM words `$6200`–`$65FF`, from bank `$10`). Palette table: `$1F:E15A`, 6 bytes {src, count, dst}. P2's pass skips both loads (`$01:DC84` → `$DC88`, `$01:DCA4` → `$DCF2`), so the loaded effect set is always P1's. The transformation tent (object `$5E`, `$2B` = `$0220`: tiles from `$7F:F700` via `$02:F50A`, uploaded to VRAM `$6200`, palette 1) overwrites the effect tiles, so at `$DCA4` in P2's pass coop.c queues P1's set again; the tent is left out of the native redraw. P2's shots are drawn natively: the sprite build draws slots 1–30 at `$01:927A` (`JSR $9289`, D = object, X = sprite buffer index) / `$01:927D` (X after), and `$01:925C` ends it. Sprites of a P2-owned slot that use tiles `$20`–`$5F` with palette 1, when her costume differs from P1's, are hidden (Y = `$E0`) and drawn as PPU extra objects in the same OAM slot from her costume's tiles (bank `$10`, list `$00:C6CE`) and palette, captured from the ROM at boot (`on_build_end` in coop.c).
- **P2 costume selector**: L/R move a pick (`$7F:F27F` = pick + 1 (was `$F275`, which collides with the event hold `CO_HELD`)), the costume button (`$02D6`, mask `$02A6` = A) puts it on, as P1's `$01:F6B5`. The HUD shows the pick in grey.
- **Climber hook**: slot 31 (`$0E40`, type `$0F`, `+0` = 1 while out), owned by whoever sends it out. It is drawn after the player by `$01:9222 JSL $00:9EF7` from its own fields (buffer index into `$0408`), so coop.c adds that range (`$01:921F` → `$01:9226`) to the native effect redraw when the hook is P2's. It follows its player with `$049C - $197E` / `$049F - $1981` (`$00:9ECC`): `$197D`–`$1982` is last frame's position, saved by `$01:8471` for P1 (not a level-start position). It is now swapped per player with the rest of `$1950`–`$19AF`, and coop_pre saves P2's from her record.
- Poking `$02C0`–`$02C3` without `$0335`/`$0336` makes the bar pick the newest costume and auto-equip the first: the HUD then shows the pick (climber) in grey while Mickey wears another. A test artefact, not a co-op bug.
- **Climber arm**: the arm is an object P2 owns; during its turn (P2's context swapped in by `on_slot_start`) it queues her body frames to VRAM `$6000`–`$61FF` (P1's tiles), which garbled Mickey. `on_slot_end` now drops those uploads too (`gfxq_drop_player`, same filter as after P2's pass). Her arm itself is drawn by the skin sheet.
- **Object owners (both players)**: `$7F:F280` = P2's slots, `$7F:F284` = P1's. A slot that appears during a player's pass, or during the turn of an object that player owns (the magician's sparkles `$16`, water drops `$12`), is that player's; one spawned by an unowned object is nobody's. Owned objects only ever see their owner (`on_slot_start`), so shots don't touch the partner. Before this, P1's firefighter hose (`$13`, spawned at `$01:E6F6`, counted in `$7E:FF13`) could run with P2's context (the "nearest player" rule) and die at once, so Mickey couldn't spray while Minnie was a firefighter; and her sparkles had no owner, so they kept Mickey's effect tiles.
- **Costume cheat**: setting `$02C1`–`$02C3` alone made the selector (`$01:F674`) take three new costumes, one a frame, leaving a wrong bar order (`$032E`/`$032F`) and pick. cheats.c now rebuilds the state as the level start does (`$01:F560`: `$0335`/`$0336`, order with the worn costume first then `$00:ED26`, mask `$00:ED2A`, `$0332` = 0, `$0337` = `$FF`).
- `$0386` ("in a sequence", INC at `$01:C6FF` and others; read only by the costume selector `$01:F69A`/`$F7B0`) is swapped per player (`$7F:F273`), so both players can confirm a costume at the same time; two tents run together without artefacts.
- **Two hooks**: the player code throws the hook only when slot 31 is free (`$01:CDD3 LDA $0E40`), so there was one hook for both. P2 now has her own hook record at `$7F:F4A0` (`$50` bytes; first put at `$7F:F940`, but `$7F:F900+type` is the game's per-type VRAM allocation table, `$02:F4C7`), swapped into `$0E40` with her context (`swap_hook`). Slot 31 in the loop is always P1's hook (never swapped by `on_slot_start`); after its turn (`$03:9139`) P2's runs once more with her context (redirect to `$03:910F`), and at `$01:9226` hers is swapped in and drawn again (`$01:9222`), that range going to the native effect redraw.
- `[brk] architectural BRK at $01:C86D` lines appear in stock 1P too (climber throw); not from co-op.
- **Entering from the beanstalk**: `$0340` = 1 makes the entrance (`$01:C782`) skip the walk-in so the player drops in place; `$01:C851` clears it. P2's clone runs its pass first on the area's first frame, took the flag and left Mickey walking in to the right; her pass now restores `$0340` like `$02BB`.

### Cutscenes / scripted events (2026-12-17)
- **1-1 house cutscene**: object `$53` (entry `$02:87E5`, spawned around camera X `$2C9`) deletes itself if `$02C4` is set; otherwise it waits for `$049C >= $030E` and the player on the ground, then INC `$0383` (stops the clock), `$0344`, `$1994`, `$0386`, sets `$02A0`/`$0498` bit 7 and points the record's resume PC at `$01:DAEA` (walk to `$0390`, then the dialogue at `$01:DB0F`-`$DB43`, poses from `$C6C5`). `$02:884D` spawns the wizard (`$40`). The text advances with a button and Start skips it; `$02:845E` gives the player back (PC `$CD5B`, STZ `$0383`). Other objects take the player the same way: `$02:856F`, `$02:BF39`, `$03:CBB7` (INC `$0383`), and `$02:8C3C`, `$02:9872`, `$02:9B6A`, `$02:C75D`, `$03:A783` (resume PC only).
- Co-op bug: an unowned object sees the nearest player each turn, so the trigger took whoever was nearest, sometimes Minnie, and the next turns could look at the other player.
- **Fix (`ev_*` in coop.c)**: an INC of `$0383` during an object's turn, with `$0498` bit 7 set, starts an event for the player whose context was in (`$7F:F274` = 1/2). Until `$0383` is 0 again (or the level reloads) every unowned object sees that player. The partner is put 24 px behind him, same Y and facing, and his coroutine is held at `$06:E1A4` (`BRK #0 : BRA`; his `+2..+5` saved at `$7F:F276`, given back afterwards). Either player's Start skips (merged into `$02D2` in the event player's pass and in the objects' turns with P2's context in). The P2 costume selector is off during an event.
- **VRAM allocator**: `$02:F458` spawns an object with a VRAM block from `$02:F48E` (per-type table `$7F:F900+type`, use counts and owners at `$194F+X` / `$1953+X`, freed at `$03:92F6`). `$1950`-`$1956` were swapped per player with the `$1950`-`$19AF` block, so an object spawned in P2's context (the wizard, when Minnie starts the cutscene) got a block that was already in use (garbled sprite). Now only `$1957`-`$19AF` is swapped.
- Minnie's surprise pose: the record has Mickey's frame `$45` (69), but frame 69 of the GBA sheet looks like a walk. That is the art; `frame.69 = N` in `skin.ini` can point it at another sheet frame.


### Round 4 (2026-12-17): z-order, music, heart containers, widescreen
- **Minnie's z-order**: her extra object took its OAM slot from the sprite buffer being built (`$7E:FA80`), but the PPU draws the OAM DMA'd earlier. When the sprites before Mickey changed in number (an enemy with 7 vs 5 pieces), she landed among his pieces and the held item flipped in front of/behind her hand. `coop_skin.c` now finds P1's body in the PPU's OAM (first run of palette-0 sprites on tiles `$00`-`$1F`) and uses his last slot with order 1: behind all of Mickey, in front of everything drawn after him.
- **Level music** is queued in `$030A` without passing the pre-opcode hook at `$01:97FF` (only `F0`/`F1` were seen), so `$7F:F80C` stayed 0 and the balloon had nothing to play. `music_watch` (coop.c) reads the ring between frames. A player out of lives now also gets the music back 60 frames after being parked. NMI drains the queue at `$00:82CC`; `F5`/`F6` take an argument byte.
- **Heart containers** raise `$02B0` of whoever touched them; co-op now gives the other player the same max (and fills the new hearts).
- **BG streaming** (for widescreen): layer records at `$1AB6 + n*$156` (`$01:C11D`), `+$4F` on, `+$2E` tilemap base, `+$3B`/`+$3F` camera, `+$34`/`+$36` last streamed, `+$28` column length, `+$2A` row length. Edge trackers at `+$00`/`+$0A`/`+$14`/`+$1E` (left/right column, top/bottom row), 10 bytes: VRAM word address, block-table index (`$7F:FC00`, `$20` a block row, blocks 256 px), offset in the block (`$20` a metatile row), quarter (bit 1 right, bit 2 bottom). Column build `$01:C201`, steps `$01:C3B9` (left) / `$01:C3F7` (right). Metatiles: word `[$7F:block+off] | $8000` → 4 tile words in bank `$0B`. The left tracker sits 2 columns left of the camera, the right 34 to the right. NMI column upload: `$00:87A1` from entries at `$1A09 + n*$10`.
- BG1SC = `$49` (64x32 at `$4800`), BG2SC = `$41` (64x32 at `$4000`) in 1-1.

## Title screen (for scripted boots, tools/dev/boot_2p.txt)

- `$012B` (word): title task resume PC in bank $00. `$9AD3` = waiting on PRESS START, `$9B2F` = 1P/2P/OPTIONS menu.
- `$0400`: menu cursor, 0 = 1P GAME, 1 = 2P GAME, 2 = OPTIONS.

### Round 5 (2026-12-20): bosses, P2 camera rooms, split-screen lag
- **Boss locks**: `$1D8D` is set by `$02:91EA` (mid-boss, wait `$02:91DD`, exit `$91E8`) and by the stage bosses' camera waits in bank `$03` (wait BRK → exit): `$E453`→`$E45D` (cam ≥ `$300`), `$E4DC`→`$E4E6` (≥ `$100`), `$E617`→`$E621` (≥ `$200`), `$E6B7`→`$E6C1` (≥ `$100`, kind `$6C`), `$CC22`→`$CC2B` (cam high byte ≥ 1, then `$1AF1` = `$100`; save0's boss). `$03:E78E` = INC `$1D8D`/`$1D8F` for the `$E4xx`/`$E6xx` ones. In split mode coop.c (`on_lock_go`) sends each exit back to its BRK until every living player is on P1's screen.
- **Boss fights at 4:3** (widescreen.c `boss_frame`): a lock that starts with hearts > 0 (a death also INCs `$1D8D`) closes black bars over the margins in 40 frames, then the field drops to 256 px; the bars open again when the lock ends. The ROM object tables keep their width (no respawn).
- **Rooms**: P2's camera (`cam2_pos`) now also avoids missing pages of `$7F:FC22` (`$01:C69B`; `$01:C5FB`/`$C651` for P1), for the whole wide field.
- **Split-screen lag**: the "free" passes (P2's sprite build ~109k master clocks, her spawner) were refunded only after the fact. The interpreter walks the beam after every opcode, and the driver's frame deadline ended the field mid-pass, so the game ran at 30 fps whenever the split view was on. `fp_begin`/`fp_end` now hold the beam (`snes_beam_hold`) and lift the deadline during those passes (save0: 60 → 110 game frames out of 120).

### Round 6 (2026-12-20): leaves in P2's view, air meter
- **Falling leaves** (2-2, save4/save8): object `$2D` at `$03:A930` is the leaf maker (fixed X `$06E8`/`$0740`/`$0798`/`$07E0`, spawns `$2D` leaves every `$C0` frames). Two causes for no leaves around Minnie in split view: (1) entries alive twice (same map entry `+$34`, e.g. slots 13 and 19) filled the table; (2) when P2's spawner restarts it sweeps from P1's camera, and the objects on the way (dead a frame later) held the 4 sprite VRAM blocks (`$194F`-`$1952`, allocator `$02:F48E`/`$F5EF`) just when the leaf maker asked for one; the spawner does not retry. `on_spawn_entry` (`$02:F389`, A = type, Y = entry offset in `$DDF0` of bank DB, `$20` = entry index) skips an entry already alive, and in P2's pass one far from her view.
- **Air** (`$01:E0D9`-`$E13A`): `$199E` = under water, `$199D` air (from `$01:C6FB+$199E`: 4 out, 238 in), DEC a frame; at 0 → `$40`, hurt (`$03:F317`) and the drowning bubble (object `$9E`, OBJ tile `$8C`, palette 3 = ROM `$1F:E646`). Magician (`$02B3` = 1) does not drown; `$1994` (event) pauses it. `air_frame` (coop.c) shows one bubble per 30 frames under each player's lives block (HUD row 5, from the frame's outer edge) (`MQ_AIR_HUD=0` turns it off).

### Round 5 (2026-12-20): HUD flash on lag frames, Mickey box revives a player

- **HUD flash** (save0): a lag frame can end inside P2's pass or an object's turn that sees her (`mid_pass()`: `CO_INP2`/`CO_ESWAP`/`s_spawn2`/`s_build2`). `$02B0`.., `$0372` and the costume bytes are hers then, and `MickeyCoopHudFrame` rebuilt P1's block with her hearts for one frame (seen as the `$D84C` hearts row flipping for one dump, every few hundred frames). It now returns early when `mid_pass()`; the HUD buffer and the skin/air latches keep the last frame's values. The enemy that "appears" there is a `$35` projectile from the `$34` enemy, which does this on its own; the lag frame only made its turn visible next to the flash.
- **Mickey box** (type `$21`, handler `$03:9C27`): created when the block is hit. At `$03:9C44` (after its first `BRK`) it picks the item from `$CDAA` (`$07` = kind: `$0E` heart, `$0F` heart container, `$0C` ..., hearts full turn into other kinds) and creates `$28` item objects through `JSL $02:F458`. `on_box_item` (coop_death.c, hook `BOX_ITEM_PC`) checks for a player hidden after the fall or out of lives (`PH_WAIT`/`PH_OUT`, parked): he goes to `PH_WAIT` with timer 1 (the parked pass makes the balloon next frame; pop refills hearts, no life paid), the item drops as well. Nobody down, a balloon already floating, or a player still falling: the item drops as usual. Test: `loadstate 1`, `poke 1F81F 5901`, `press p2:b 25` (P2 jumps into the box).
- **P2's spawner restart / retry** (save1, ghosts `$3A` above Minnie only appearing when Mickey walked right): the spawner (`$02:F21D`) only checks a 32-px column when its window edge steps onto it (`$1F72` = camera in 32-px steps, `$1F70` left column, `$1F6E` one past the right, 18 columns; whole Y window `$1AF5-$40..+$140`). P2's spawner restarted from a copy of P1's window, so the columns both windows shared were never checked. Now on a restart (level, split opening, state load via `MickeyCoopOnStateLoaded`) the copied window is moved by whole columns to just beside her view, at her Y, and sweeps across it. Second cause: `$02:F458` fails (`$02:F489`) when the 4 sprite VRAM blocks (`$194F`-`$1952`) are all held by the types in P1's view; the spawner never asks again. `on_spawn_fail` marks it, and P2's spawner sweeps her view again once a block is free (at most every 30 frames). Hardware limit stays: with 4 other types on screen her enemies still wait for a free block.
- **HUD costume icons**: tile `$80` (palette 5) is the climber's green alpine hat, `$84` (palette 0) the magician's glove; `kIcon` had them swapped.
