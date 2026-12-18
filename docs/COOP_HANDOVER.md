# Handover: true simultaneous 2P co-op mod

The goal, decided with the owner on 2026-12-14:
- The game's 2P mode becomes **simultaneous co-op**. Player 2 is a second character in the level who moves, jumps, attacks, collides and takes damage, and the camera handles both players.
- **P2's sprites can be replaced** with PNG sheets shipped in the mod package. A mapping file says which part of which PNG is each animation frame. The owner has GBA Minnie sheets at the repo root (`Game Boy Advance - ... - Minnie*.png`) as the first skin.
- It ships as a mod package, default off, under `mods/preloaded/packages/`. See `snesrecomp/docs/MOD_PACKAGES.md`. Native behaviour is a trusted plugin registered with `SNES_MOD_CONSTRUCTOR`.
- The work is staged. Each stage should be playable before the next one starts.

The SNES game has **no co-op code**. Its 2P mode alternates turns. Everything known is in `docs/COOP_RE_NOTES.md`, and the RAM names are in `src/variables.h`.

## Ready to use

- Boot to any level in about 9 seconds: `tools/dev/start_level.sh W A 2p`.
- Clock freeze: `MQ_FREEZE_TIMER=1`.
- Headless scripted input (P1 and P2), RAM/OAM/VRAM dumps and screenshots, about 3 seconds per run. See "Tools" in the notes.
- A disassembler and an operand scanner in `tools/dev/re/`.
- Both pads are already read every frame: P2 is at `$02CA` (held) and `$02CE` (pressed). Gameplay input goes through one point: `$01:BC01` copies pad `$0289` into `$02D0`–`$02D9`.

## TODO, in order

### 1. Find the player object (reverse engineering, no code changes)
1. Run `start_level.sh 0 0`, then script: idle, `press right 30`, `press b` (jump), with dumps between each step. Diff the WRAM dumps to find Mickey's X, Y, velocity, state and facing. The external codes `$04AD` and `$04B6` suggest the object is near `$0480`–`$04FF`.
2. Find the object table: where the player record starts, its size, where enemy records sit, and the update loop that walks them.
3. Find the player's update routine. Start from the readers of `$02D0`–`$02D9` (run `scan.py` over 02D0–02D9; most hits are in bank 01 at $D0xx–$EDxx). Document its entry point, how it reads input, and which RAM it owns.
4. Find the player's sprite path: how it builds OAM (metasprite tables, tile and palette uploads to VRAM). Diff the OAM dumps.
5. Find the camera (scroll registers and their RAM copies), the damage and hurt state, death, and the costume abilities.

Deliverable: extend `docs/COOP_RE_NOTES.md` and `src/variables.h`.

### 2. Second player object (first playable stage)
Approach options. Pick one after step 1.
- **A. Run the player routine twice.** Each frame, swap a P2 copy of the player record and the per-player globals in, set `$0289` = 1 so the input copy reads pad 2, run the update, then swap back. This reuses all the game's physics and collision. The risk is any global state the player routine writes outside its record.
- **B. Spawn a second player-type object in a free slot** of the game's own object table, if the engine allows more than one. Needs the routine to be indexed by object (X/Y register) rather than hard-coded.

The hook point is the host: `before_run_frame`/`after_run_frame` in `src/main.c`. For mid-frame work, use ROM patches in the same style as `MQ_START_LEVEL`: hooks into stubs placed in `$FF` padding (`$06:E11F`, 177 bytes; `$06:E120` is already used by the level boot stub, so put new stubs after it). Note that `I_RESET` and `I_NMI` are compiled to native code and ignore ROM patches.

The alternating logic must be turned off in co-op. Patch the death handling at `$01:DF9B` and `$00:9BAD` so a death does not swap players or restart the level. Decide the rules: shared or separate lives, and whether a dead player respawns next to the living one.

### 3. Camera
Follow the midpoint of the two players, or follow P1 and pull P2 back to the screen edge. Keep both players on screen.

### 4. P2 graphics (replaceable sprites)
- First step: P2 is a palette-swapped Mickey. This needs one free sprite palette (check CGRAM).
- Final: PNG sheets plus a mapping manifest in the mod package. The host converts frames to 4bpp tiles in a VRAM region the game doesn't use, and P2's metasprite points there. Map P2's animation states (stand, walk, jump, attack, hurt, per costume) to frames. Check the VRAM budget for each level. Alternatively, draw P2 natively over the presented frame, but that loses sprite priority.
- Write a small tool or the loader that slices the sheets. The GBA Minnie sheets will need cropping and a reduced palette (15 colours plus transparent).

### 5. Package
Create `mods/preloaded/packages/<id>/<version>/manifest.toml`. Target `game_id` and SHA-256 come from `rom_identity.txt`. Add a feature `coop` (default off) with options: lives mode, camera mode, P2 skin. Plugin registration lives in game code. Turning the feature off must restore stock alternating 2P.

### 6. Hardening
- Pause and menus with two players.
- Boss fights, autoscrolling areas, costume shop or stores.
- Level transitions, game over and continue.
- Netplay: the two players can be on different machines, because the framework supports this. Keep all co-op state in WRAM or in the snapshot.

## Gotchas

- **Save states don't work.** Loading one freezes the game (see "Known problems" in the notes). Use `start_level.sh` plus scripts rather than states.
- `dis65.py` must not be renamed to `dis.py`, because that name shadows Python's standard `dis` module. Run the tools with `python -I`, except `sheet.py`, which needs Pillow from user site-packages.
- `scan.py` is a byte scan, so verify each hit by disassembling around it.
- `build-lua/` is an unused Lua-bridge build from early exploration, and it can be deleted. The desktop host never starts the Lua bridge.
- Framework (`snesrecomp/`) edits are lost on a submodule update, so keep title logic in `src/`.
