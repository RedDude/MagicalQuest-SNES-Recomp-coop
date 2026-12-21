/* Widescreen (mod "mq.widescreen"). The runner renders a field wider than
 * 256 px (native_widescreen); this file makes the game's levels fill it.
 *
 * Width: from the window's shape (8:7 pixels), at most WS_MAX px a side, so
 * a 16:9 window gets about 46 px each side and a 4:3 one the stock picture.
 * MQ_WS=<px> forces a margin (0 = off).
 *
 * Background: each of the two scrolling layers is a record at $1AB6 + n*$156
 * ($01:C11D walks them; +$4F = 0 when the layer is off, +$2E = tilemap base,
 * +$3B/+$3F = its camera). The game streams one 8-px column (and row) at a
 * time into a 64x32 tilemap, from four edge trackers of 10 bytes in the
 * record: +$00 left column, +$0A right column, +$14 top row, +$1E bottom
 * row. A tracker is { +0 VRAM word address, +2 index into the block table
 * $7F:FC00 (a block = 256x256 px, $20 bytes a block row), +4 offset in the
 * block ($20 a metatile row, 2 a metatile), +8 quarter of the metatile (bit 1
 * right half, bit 2 bottom half) }. A column ($01:C201) is $28 tiles down from
 * the tracker: metatile id = word [$7F:block + off] | $8000, tile = word
 * [bank:id + quarter], bank = record +$4C ($0B or $0E). The left tracker is 2 columns left of the camera, the
 * right one 34 to the right: only one column past the stock 256-px view.
 *
 * Every frame in a level, copies of the left/right trackers are stepped
 * outward ($01:C3B9 / $01:C3F7, ported) and the columns they reach are
 * written into VRAM, so the margins show the level. The 64-column map has
 * room: the view plus both margins is at most 2 + 32 + 2*9 columns. The
 * game's own state is not touched; it later streams the same tiles there.
 *
 * Outside a level (no HUD in the BG3 buffer) the margins are drawn black.
 *
 * Objects (ported from MagicalQuestTrilogy-NX, MIT): the game only keeps
 * objects alive and spawns them near the stock 256-px view, so the margins
 * would be empty. These ROM tables are widened by the margin (in the
 * runner's private ROM copy, nothing on disk changes), and put back at 4:3:
 *   $00:B9CC  on-screen test pairs (a, b): on screen when (cx - x + a) < b
 *   $00:CD02/$00:CD5A  active ranges, same pairs (kill when out of range)
 *   $02:F1E3/$02:F1F6  spawn window right/left edge (camera + $140 / - $40)
 *   $02:F206/$02:F2D5  buckets spawned at a level's start / vertical scroll
 * Our picture is centred on the camera, so each side grows by the margin:
 * a += m, b += 2m. At a level's start the camera centre ($1DBC/$1DBE) is set
 * before the spawn, or the wide window's objects are killed as out of range.
 * Not ported: NX's deferred spawn of the 4-entry-pool kinds (needs code
 * injection) and its true-X OAM capture (the PPU's 9-bit decode is already
 * unambiguous for margins up to 64 px). */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "common_rtl.h"
#include "snes/ppu.h"
#include "mod_runtime.h"
#include "snes/interp_bridge.h"

#define WS_PKG     "mq.widescreen"
#define WS_MAX     64
#define LAYER0     0x1AB6u
#define LAYER_SZ   0x156u
#define BLOCKS     0x1FC00u        /* $7F:FC00 */

static const uint8_t *s_rom;
static size_t s_rom_size;
static int s_on = -1;               /* mod switch, -1 = not read yet */
static int s_force = -1;            /* MQ_WS */
static int s_extra;                 /* margin of the frame being drawn */
static int s_level;
static int s_patched = -1;          /* margin the ROM tables are widened for */
static uint8_t s_orig[40 + 0x6C + 6];

#define CULL_OFF   0x39CCu          /* $00:B9CC, 10 pairs */
#define CULL_LEN   40
#define RANGE_OFF  0x4D02u          /* $00:CD02 */
#define RANGE_LEN  0x6C
#define SP_RIGHT   0x171E3u
#define SP_LEFT    0x171F6u
#define SP_COUNT   0x17206u
#define SP_VCOUNT  0x172D6u

static void ws_activated(void) {}
SNES_MOD_CONSTRUCTOR(register_ws_mod) { snes_mod_register_activation_plugin(WS_PKG, ws_activated); }

/* Co-op split screen (coop.c) needs the widest field the 64-column tilemap
 * allows: trackers 2 left / 34 right plus 13 columns each side = 63. */
int MickeyCoopSplit(void);
#define SPLIT_EXTRA 96

static int ws_on(void)
{
    if (MickeyCoopSplit()) return 1;
    if (s_force >= 0) return s_force > 0;
    if (s_on < 0) s_on = snes_mod_runtime_feature_enabled_c(WS_PKG, "widescreen");
    return s_on;
}

static void on_spawn_init(CpuState *cpu, uint32_t pc);
static void on_spawn_step(CpuState *cpu, uint32_t pc);
static void on_spawn_lists(CpuState *cpu, uint32_t pc);
static void on_cam_bounds(CpuState *cpu, uint32_t pc);
void MickeyCamRooms(int *cx, int *cy, int e);   /* coop_split.c */
int MickeyArenaCam(void);                       /* coop_split.c: the stage's lock, -1 none */
static void on_stream(CpuState *cpu, uint32_t pc);
static void on_player_clamp(CpuState *cpu, uint32_t pc);
static void ws_boss_install(void);
int MickeyClampIndex(const CpuState *cpu);   /* coop.c */
void MickeyWsOnRomLoaded(const uint8_t *rom, size_t size)
{
    s_rom = rom; s_rom_size = size;
    const char *v = getenv("MQ_WS");
    if (v && *v) s_force = atoi(v) > WS_MAX ? WS_MAX : atoi(v);
    /* run-time checks inside (split may turn the field on later) */
    interp_bridge_add_pre_opcode_hook(0x01C57Au, on_cam_bounds);
    interp_bridge_add_pre_opcode_hook(0x01C119u, on_stream);
    ws_boss_install();
    interp_bridge_add_pre_opcode_hook(0x01E500u, on_player_clamp);
    /* always: co-op split turns the wide field on after load (checks s_extra) */
    interp_bridge_add_pre_opcode_hook(0x02F1B0u, on_spawn_init);
    interp_bridge_add_pre_opcode_hook(0x02F21Du, on_spawn_step);
    interp_bridge_add_pre_opcode_hook(0x02F1C0u, on_spawn_lists);
    if (ws_on()) fprintf(stderr, "widescreen: enabled\n");
}

/* Boss and mid-boss fights are shown at 4:3: the arenas are made for the
 * 256-px view (walls, the boss's entrance and flight). $1D8D != 0 holds the
 * camera there (1 = mid-boss, $02:91EA; 2 = boss, $03:E6B9 puts the camera
 * on the arena first). A death also INCs it ($01:DF41, with hearts at 0):
 * a lock that starts with no hearts left is not a fight. The object tables
 * keep their width (s_table_extra) so nothing is spawned or killed again. */
static int s_boss, s_lock_prev, s_table_extra;
/* The change is eased: black bars close over the margins in EASE_FRAMES
 * (smoothstep), then the field drops to 256 px (the host pillarboxes it the
 * same way); after the fight the field is wide again behind full bars that
 * open. s_bar = bar width each side; the players are held inside what is
 * still visible (MickeyWsExtra). */
#define EASE_FRAMES 40
static int s_ease_t, s_bar, s_full;
/* The instructions that set the lock for a fight ($02:91EA mid-bosses, $03:E78E
 * and $CC37 stage bosses, $02:B0D4/$B12C/$B2C2 stage $1F, $02:BACA stage $08):
 * in co-op $02B1 is P1's, 0 when he is out and P2 starts the fight alone. */
static const uint32_t k_lock_set[] = { 0x0291EAu, 0x03E78Eu, 0x03CC37u, 0x02B0D4u, 0x02B12Cu, 0x02B2C2u, 0x02BACAu };
static int s_lock_set;
static void on_lock_set(CpuState *cpu, uint32_t pc) { (void)cpu; (void)pc; s_lock_set = 1; }
static void ws_boss_install(void)
{
    for (unsigned i = 0; i < sizeof k_lock_set / sizeof *k_lock_set; i++) interp_bridge_add_pre_opcode_hook(k_lock_set[i], on_lock_set);
}
#define FINAL_STAGE 0x1B      /* the last boss: one screen, never sets $1D8D */
static int level_up(void);
static void boss_frame(void)
{
    int lock = g_ram[0x1D8D];
    if (g_ram[0x02AD] == FINAL_STAGE && level_up()) s_boss = 1;
    else if (!lock) s_boss = 0;
    else if (s_lock_set) s_boss = 1;
    else if (!s_lock_prev) s_boss = g_ram[0x02B1] != 0 || lock >= 2;
    s_lock_prev = lock;
    s_lock_set = 0;
}
int MickeyWsBoss(void) { return s_boss; }

/* prepare_frame: the frame width for this window. */
int MickeyWsFrameWidth(int drawable_w, int drawable_h)
{
    int extra = 0;
    if (MickeyCoopSplit()) extra = SPLIT_EXTRA;
    else if (s_force >= 0) extra = s_force;
    else if (ws_on() && drawable_w > 0 && drawable_h > 0) {
        /* 224 lines of 8:7 pixels: width in pixels = 224 * aspect * 7/8 */
        double w = 224.0 * drawable_w / drawable_h * 7.0 / 8.0;
        extra = (int)((w - 256.0) / 2.0);
        if (extra > WS_MAX) extra = WS_MAX;
        if (extra < 8) extra = 0;
        extra &= ~1;
    }
    s_full = extra;
    if (s_boss && s_ease_t >= EASE_FRAMES) extra = 0;   /* bars closed: 4:3 */
    s_extra = extra;
    return 256 + 2 * extra;
}

/* Visible margin in a level (0 elsewhere); coop.c widens its screen bounds. */
int MickeyWsExtra(void) { int v = s_extra - s_bar; return s_level && v > 0 ? v : 0; }

static uint16_t rd16(uint32_t a) { return (uint16_t)(g_ram[a] | g_ram[a + 1] << 8); }

/* A level is up when the BG3 HUD buffer ($7E:D800, $40 bytes a row) has the
 * stock face (row 1, col 18) or the co-op HUD's frame (row 1, P1's column). */
int MickeyCoopHudP1Col(void);   /* src/coop.c */
static int level_up(void)
{
    uint16_t stock = rd16(0xD800 + 0x40 + 18 * 2), coop = rd16(0xD800 + 0x40 + MickeyCoopHudP1Col() * 2);
    return stock == 0x206C || coop == 0x2064;
}

int MickeyWsLevelUp(void) { return level_up(); }   /* a level's HUD is up (debug_collision.c) */

typedef struct { uint16_t vram, blk, off, quarter; } Tracker;

static void tr_load(Tracker *t, uint32_t a)
{
    t->vram = rd16(a); t->blk = rd16(a + 2); t->off = rd16(a + 4); t->quarter = rd16(a + 8);
}

/* $01:C3F7 */
static void step_right(Tracker *t)
{
    uint8_t lo = (uint8_t)t->vram, hi = (uint8_t)(t->vram >> 8);
    lo++;
    if (!(lo & 0x1F)) { lo--; lo &= 0xE0; hi ^= 4; }
    t->vram = (uint16_t)(lo | hi << 8);
    t->quarter ^= 2;
    if (t->quarter & 2) return;
    uint8_t o = (uint8_t)t->off;
    if ((o & 0x1E) == 0x1E) { o &= 0xE0; t->blk += 2; }
    else o += 2;
    t->off = (uint16_t)((t->off & 0xFF00) | o);
}

/* $01:C3B9 */
static void step_left(Tracker *t)
{
    uint8_t lo = (uint8_t)t->vram, hi = (uint8_t)(t->vram >> 8);
    lo--;
    if ((lo & 0x1F) == 0x1F) { lo++; lo |= 0x1F; hi ^= 4; }
    t->vram = (uint16_t)(lo | hi << 8);
    t->quarter ^= 2;
    if (!(t->quarter & 2)) return;
    uint8_t o = (uint8_t)t->off;
    if (!(o & 0x1E)) { o |= 0x1E; t->blk -= 2; }
    else o -= 2;
    t->off = (uint16_t)((t->off & 0xFF00) | o);
}

static uint16_t rom16(uint8_t bank, uint16_t addr)
{
    if (addr < 0x8000) return 0;
    size_t o = (size_t)(bank & 0x7F) * 0x8000 + (addr - 0x8000);
    return o + 1 < s_rom_size ? (uint16_t)(s_rom[o] | s_rom[o + 1] << 8) : 0;
}

/* $01:C201: one column of n tiles from the tracker's row down, into VRAM. */
static void build_column(const Tracker *t0, uint32_t layer, int n)
{
    Tracker t = *t0;
    uint8_t bank = g_ram[layer + 0x4C];
    uint32_t wbank = (g_ram[layer + 0x46] & 1) ? 0x10000u : 0;   /* $7E / $7F */
    int row = (t.vram >> 5) & 31;
    uint16_t base = (uint16_t)(t.vram & ~0x03E0);
    for (int i = 0; i < n; i++) {
        uint16_t blk = rd16((BLOCKS + t.blk) & 0x1FFFF);
        if (blk & 0x8000) blk = 0;                  /* BPL: else block 0 */
        uint16_t mt = (uint16_t)(rd16((wbank + (uint16_t)(blk + t.off)) & 0x1FFFF) | 0x8000);
        uint16_t tile = rom16(bank, (uint16_t)(mt + t.quarter));
        g_ppu->vram[(base | (uint16_t)(((row + i) & 31) << 5)) & 0x7FFF] = tile;
        t.quarter ^= 4;
        if (t.quarter & 4) continue;
        t.off = (uint16_t)((t.off + 0x20) & 0x1FE);
        if (t.off < 0x20) t.blk += 0x20;
    }
}

/* A layer's width in 256-px blocks: the level's (camera 0..$1D82 + 256)
 * times the layer's scroll ratio to the main camera. 0 = not known yet. */
int MickeyWsLayerBlocks(uint32_t layer)
{
    static int ratio256[2] = { 256, 0 };
    int l = layer == LAYER0 ? 0 : 1;
    int cam = rd16(0x1AF1), lc = rd16(layer + 0x3B), lc0 = rd16(LAYER0 + 0x3B);
    if (l == 0) ratio256[0] = 256;
    else if (lc0 >= 64) ratio256[1] = (int)((long)lc * 256 / lc0);
    (void)cam;
    if (!ratio256[l]) return 0;
    long w = (long)(rd16(0x1D82) + 256) * ratio256[l] / 256;
    return (int)((w + 255) / 256);
}

static void fill_margins(int extra)
{
    int cols = (extra + 7) / 8 + 1;          /* past the trackers' own column */
    for (int l = 0; l < 2; l++) {
        uint32_t layer = LAYER0 + (uint32_t)l * LAYER_SZ;
        if (!g_ram[layer + 0x4F]) continue;
        /* a tilemap 32 tiles wide (BGnSC bit 0 clear) is a small map that
         * repeats (clouds that drift on their own), not streamed level data:
         * its margins are the tilemap wrapping; writing columns breaks it */
        if (!(g_ppu->bgXsc[l] & 1)) continue;
        int n = rd16(layer + 0x28);
        if (n <= 0 || n > 32) continue;
        Tracker t;
        tr_load(&t, layer + 0x0A);              /* right */
        for (int k = 0; k <= cols; k++) { build_column(&t, layer, n); step_right(&t); }
        tr_load(&t, layer + 0x00);              /* left */
        /* Columns left of the layer's world x 0 (a parallax layer moves
         * slower than the camera kept inside the level, so its margin can
         * reach past its start): taken from its other end, wrapped. */
        int wx = (rd16(layer + 0x3B) - 16) & ~7;   /* the left tracker's column */
        int wb = MickeyWsLayerBlocks(layer);
        for (int k = 0; k <= cols; k++) {
            if (wx >= 0 || layer == LAYER0) build_column(&t, layer, n);   /* main layer: margins past x 0 are blanked */
            else if (wb > 0) { Tracker e2 = t; e2.blk = (uint16_t)(e2.blk + 2 * wb); build_column(&e2, layer, n); }
            step_left(&t);
            wx -= 8;
        }
    }
}

static void tr_save(const Tracker *t, uint32_t a)
{
    g_ram[a] = (uint8_t)t->vram; g_ram[a + 1] = (uint8_t)(t->vram >> 8);
    g_ram[a + 2] = (uint8_t)t->blk; g_ram[a + 3] = (uint8_t)(t->blk >> 8);
    g_ram[a + 4] = (uint8_t)t->off; g_ram[a + 5] = (uint8_t)(t->off >> 8);
    g_ram[a + 8] = (uint8_t)t->quarter; g_ram[a + 9] = (uint8_t)(t->quarter >> 8);
}

/* One 8-px row down / up (the column build's own step, $01:C201). */
static void step_down(Tracker *t)
{
    int row = (t->vram >> 5) & 31;
    t->vram = (uint16_t)((t->vram & ~0x03E0) | ((row + 1) & 31) << 5);
    t->quarter ^= 4;
    if (t->quarter & 4) return;
    t->off = (uint16_t)((t->off + 0x20) & 0x1FE);
    if (t->off < 0x20) t->blk += 0x20;
}
static void step_up(Tracker *t)
{
    int row = (t->vram >> 5) & 31;
    t->vram = (uint16_t)((t->vram & ~0x03E0) | ((row - 1) & 31) << 5);
    t->quarter ^= 4;
    if (!(t->quarter & 4)) return;
    if (t->off < 0x20) t->blk -= 0x20;
    t->off = (uint16_t)((t->off - 0x20) & 0x1FE);
}

/* $01:C119, the layers' streaming: it moves each layer's edge trackers one
 * 8-px column/row a frame toward the layer's camera (+$3B/+$3F; +$34/+$36 =
 * where it has streamed to). The stock camera moves at most a few px a
 * frame, but co-op can jump it (the split screen's camera takes P2's place
 * when P1 goes down): the game would then sweep the whole way, a column a
 * frame, over the visible map (a "wave" of wrong tiles). Instead the trackers
 * are moved to the new camera at once and the whole map is rebuilt there. */
#define JUMP_MIN 16
static int s_jumped;
static int s_snap;                   /* co-op snapped the camera: rows may jump too */
void MickeyWsCamSnap(void) { s_snap = 1; }
static int s_clamp;                  /* level start: put the camera in bounds once the layers are up */
static int s_realign;                /* a state was loaded: check the trackers once */
static int s_respawn;                /* spawner edges are for another width: set them up again */
void MickeyWsOnStateLoaded(void) { s_realign = 1; s_respawn = 1; }
static void on_stream(CpuState *cpu, uint32_t pc)
{
    (void)cpu; (void)pc;
    if (!g_ppu || !s_rom) return;
    int moved = 0;
    /* Level start: the game laid both layers out for camera 0 (world and
     * VRAM agree). Move the camera now; the jump below moves the trackers
     * and rebuilds the map, and the background's camera follows the main
     * one as $01:C59F does once play starts (modes 0 and 8: half speed). */
    if (s_clamp && g_ram[LAYER0 + 0x4F] && rd16(LAYER0 + 0x00)) {
        s_clamp = 0;
        on_cam_bounds(cpu, pc);
        uint8_t mode = g_ram[0x03F7];
        uint16_t bx = rd16(0x1AF1);
        if (mode == 0 || mode == 8) bx >>= 1;
        g_ram[0x1C47] = (uint8_t)bx; g_ram[0x1C48] = (uint8_t)(bx >> 8);
    }
    for (int l = 0; l < 2; l++) {
        uint32_t layer = LAYER0 + (uint32_t)l * LAYER_SZ;
        if (!g_ram[layer + 0x4F]) continue;
        /* a tilemap 32 tiles wide (BGnSC bit 0 clear) is a small map that
         * repeats (clouds that drift on their own), not streamed level data:
         * its margins are the tilemap wrapping; writing columns breaks it */
        if (!(g_ppu->bgXsc[l] & 1)) continue;
        /* The tilemap must hold world column c at VRAM column c & 63 (the
         * PPU scrolls by the camera): the left tracker is 2 columns left of
         * where the layer has streamed to. A state saved while that was off
         * (an early camera clamp used to shift it) is put right here. */
        if (s_realign) {
            Tracker t0;
            tr_load(&t0, layer + 0x00);
            int want = (rd16(layer + 0x34) / 8 - 2) & 63;
            int have = (t0.vram & 31) | ((t0.vram >> 10) & 1) << 5;
            int d = (want - have) & 63;
            if (d) {
                for (int k = 0; k < 4; k++) {
                    uint32_t a = layer + (uint32_t)k * 10;
                    uint16_t v = rd16(a);
                    int c = (((v & 31) | ((v >> 10) & 1) << 5) + d) & 63;
                    v = (uint16_t)((v & ~0x041F) | (c & 31) | (c >> 5) << 10);
                    g_ram[a] = (uint8_t)v; g_ram[a + 1] = (uint8_t)(v >> 8);
                }
                int n = rd16(layer + 0x28);
                if (n > 0 && n <= 32) {
                    tr_load(&t0, layer + 0x00);
                    for (int k = 0; k < 38; k++) { build_column(&t0, layer, n); step_right(&t0); }
                    moved = 1;
                }
            }
        }
        int dx = (int16_t)(rd16(layer + 0x3B) - rd16(layer + 0x34));
        int dy = (int16_t)(rd16(layer + 0x3F) - rd16(layer + 0x36));
        /* Horizontal only in general: the game streams rows itself (a
         * vertical jump rebuilt from the trackers broke the map under READY's
         * fall). Co-op's camera snap to P2 (MickeyWsCamSnap) also jumps rows:
         * left to the game, a row a frame, that was waves of wrong tiles. */
        int vy = s_snap && (dy >= JUMP_MIN || dy <= -JUMP_MIN);
        if ((dx < JUMP_MIN && dx > -JUMP_MIN) && !vy) continue;
        int nx = (dx < JUMP_MIN && dx > -JUMP_MIN) ? 0 : dx / 8, ny = vy ? dy / 8 : 0;
        /* not a sane jump: past any level (a co-op snap to P2 can cross most of one) */
        if (nx > 1024 || nx < -1024 || ny > 200 || ny < -200) continue;
        for (int k = 0; k < 4; k++) {
            Tracker t;
            tr_load(&t, layer + (uint32_t)k * 10);
            for (int i = 0; i < nx; i++) step_right(&t);
            for (int i = 0; i > nx; i--) step_left(&t);
            for (int i = 0; i < ny; i++) step_down(&t);
            for (int i = 0; i > ny; i--) step_up(&t);
            tr_save(&t, layer + (uint32_t)k * 10);
        }
        int sx = rd16(layer + 0x34) + nx * 8, sy = rd16(layer + 0x36) + ny * 8;
        g_ram[layer + 0x34] = (uint8_t)sx; g_ram[layer + 0x35] = (uint8_t)(sx >> 8);
        g_ram[layer + 0x36] = (uint8_t)sy; g_ram[layer + 0x37] = (uint8_t)(sy >> 8);
        /* the view: from the left tracker, 2 + 32 + 2 columns */
        int n = rd16(layer + 0x28);
        if (n <= 0 || n > 32) continue;
        Tracker t;
        tr_load(&t, layer + 0x00);
        for (int k = 0; k < 38; k++) { build_column(&t, layer, n); step_right(&t); }
        moved = 1;
    }
    s_realign = 0;
    s_snap = 0;
    if (moved && s_extra > 0) fill_margins(s_extra);
    if (moved) s_jumped = 1;
}

/* draw_frame: 1 once after a frame whose camera jumped (its sprites and the
 * PPU's picture are still half the old place's): show the last one again. */
int MickeyWsTakeJump(void) { int j = s_jumped; s_jumped = 0; return j; }

static int r16(const uint8_t *r, size_t o) { return r[o] | r[o + 1] << 8; }
static void w16(uint8_t *r, size_t o, int v) { r[o] = (uint8_t)v; r[o + 1] = (uint8_t)(v >> 8); }

static void widen_pair(uint8_t *r, size_t off, int m)
{
    int a = r16(r, off), b = r16(r, off + 2);
    if (a < 0x80 || b != 2 * a) return;
    w16(r, off, a + m);
    w16(r, off + 2, b + 2 * m);
}

/* Widen the object tables for margin m (0 = stock). Idempotent per m. */
static void patch_tables(int m)
{
    if (m == s_patched || !g_rom || s_rom_size < 0x18000) return;
    uint8_t *r = (uint8_t *)g_rom;                 /* the runner's private copy */
    if (s_patched < 0) {                           /* first time: check + keep originals */
        if (r16(r, SP_RIGHT) != 0x0140 || r16(r, SP_LEFT) != 0x0040 || r[SP_COUNT] != 0x0D ||
            r[SP_VCOUNT] != 0x0D || r[SP_VCOUNT - 1] != 0xA0) { s_patched = -2; return; }
        memcpy(s_orig, r + CULL_OFF, CULL_LEN);
        memcpy(s_orig + CULL_LEN, r + RANGE_OFF, RANGE_LEN);
        w16(s_orig, CULL_LEN + RANGE_LEN, r16(r, SP_RIGHT));
        w16(s_orig, CULL_LEN + RANGE_LEN + 2, r16(r, SP_LEFT));
        s_orig[CULL_LEN + RANGE_LEN + 4] = r[SP_COUNT];
        s_orig[CULL_LEN + RANGE_LEN + 5] = r[SP_VCOUNT];
    }
    if (s_patched == -2) return;
    if (s_patched >= 0) s_respawn = 1;            /* width changed in play: edges too */
    s_patched = m;
    memcpy(r + CULL_OFF, s_orig, CULL_LEN);
    memcpy(r + RANGE_OFF, s_orig + CULL_LEN, RANGE_LEN);
    w16(r, SP_RIGHT, r16(s_orig, CULL_LEN + RANGE_LEN));
    w16(r, SP_LEFT, r16(s_orig, CULL_LEN + RANGE_LEN + 2));
    r[SP_COUNT] = s_orig[CULL_LEN + RANGE_LEN + 4];
    r[SP_VCOUNT] = s_orig[CULL_LEN + RANGE_LEN + 5];
    if (m <= 0) return;
    for (int i = 0; i + 1 < CULL_LEN / 2; i += 2) widen_pair(r, CULL_OFF + i * 2, m);
    for (int k = 0; k < 14; k++) widen_pair(r, RANGE_OFF + 8 * k, m);
    for (int j = 0; j < 4; j++) {
        size_t off = RANGE_OFF + 0x58 + 4 * j;     /* (shared ones are done) */
        if ((off - RANGE_OFF) % 8 != 0) widen_pair(r, off, m);
    }
    /* Exactly 64 + m, not rounded to buckets: an object spawned past its
     * class's active range would be killed at once. */
    int pad = 64 + m, count = (256 + 2 * pad + 31) / 32 + 1;
    if (count > 40) count = 40;
    w16(r, SP_RIGHT, 256 + pad);
    w16(r, SP_LEFT, pad);
    r[SP_COUNT] = r[SP_VCOUNT] = (uint8_t)count;
}

/* $02:F1B0, a level's spawn set-up: the object code tests each object against
 * the camera centre ($1DBC/$1DBE) but the game sets it ~16 frames later, so
 * the wide window's objects would be killed as out of range. Set it now. */
static void on_spawn_init(CpuState *cpu, uint32_t pc)
{
    (void)cpu; (void)pc;
    if (s_extra <= 0) return;
    /* the camera is put in bounds once the layers are up (on_stream), so
     * READY already shows the wide field */
    s_clamp = 1;
    uint16_t cx = (uint16_t)(rd16(0x1AF1) + 0x80), cy = (uint16_t)(rd16(0x1AF5) + 0x80);
    g_ram[0x1DBC] = (uint8_t)cx; g_ram[0x1DBD] = (uint8_t)(cx >> 8);
    g_ram[0x1DBE] = (uint8_t)cy; g_ram[0x1DBF] = (uint8_t)(cy >> 8);
}

/* $01:C57A, right after the game clamps the camera X to 0..$1D82 ($01:C565):
 * the wide picture shows camera - m .. camera + 256 + m, so keep the camera
 * m px inside each end, or the margins show the level's unbuilt edges (1-1's
 * left side). A level narrower than the field is centred. Boss arenas
 * ($1D8D, scroll frozen) are left alone. */
static int boss_ahead(void)
{
    for (int n = 1; n < 31; n++) {
        uint32_t b = 0x490 + 0x50 * n;
        if (g_ram[b] && g_ram[b + 6] == 0x6C) return 1;
    }
    return 0;
}

static void on_cam_bounds(CpuState *cpu, uint32_t pc)
{
    (void)cpu; (void)pc;
    int m = s_extra;
    /* A fight: the wide field keeps the camera a margin away from missing
     * pages, so the lock could close with it past the arena (stage $05:
     * $600 for $530, stage $01: $C40 for $C00) and the 4:3 picture showed
     * the wrong place. Ease it onto the arena while the bars close. */
    if (s_boss && s_full > 0 && g_ram[0x1D8D]) {
        int a = MickeyArenaCam(), c = rd16(0x1AF1);
        if (a >= 0 && c != a) {
            c = c > a ? (c - a > 3 ? c - 3 : a) : (a - c > 3 ? c + 3 : a);
            g_ram[0x1AF1] = (uint8_t)c; g_ram[0x1AF2] = (uint8_t)(c >> 8);
        }
        return;
    }
    if (m <= 0 || g_ram[0x1D8D]) return;   /* not s_level: from the level's first frame */
    int cam = rd16(0x1AF1), cmax = rd16(0x1D82);
    /* A stage boss's controller (kind $6C) waits for the camera to reach the
     * level's end ($03:E453.. / $CC22: cam >= $1D82), which the margin would
     * never allow: let the camera go all the way then. The lock closes the
     * bars (boss_frame) and the columns past the end are blanked meanwhile. */
    int right = boss_ahead() ? cmax : cmax - m;
    if (cmax >= 2 * m) { if (cam < m) cam = m; if (cam > right) cam = right; }
    else if (right == cmax) { if (cam < cmax / 2) cam = cmax / 2; }
    else cam = cmax / 2;
    /* nor the pages the level lacks (a room's missing corner, 1-2's lower
     * right): the margins would show them. P2's camera does the same
     * (coop_split.c cam_rooms). */
    /* The game clamps y only after this ($01:C57D): a player high up makes it
     * negative here, which read as a missing page and threw the camera a
     * screen back (stage $05's top: its mid-boss never started). */
    int camy = (int16_t)rd16(0x1AF5), ymax = rd16(0x1D84);
    if (camy > ymax) camy = ymax;
    if (camy < 0) camy = 0;
    int camy0 = camy;
    if (s_level) MickeyCamRooms(&cam, &camy, m);   /* the title has no room table: it broke the menu */
    if (camy != camy0) {
        g_ram[0x1AF5] = (uint8_t)camy; g_ram[0x1AF6] = (uint8_t)(camy >> 8);
        s_snap = 1;                            /* rows jump: rebuild them */
    }
    if (cam == rd16(0x1AF1)) return;
    g_ram[0x1AF1] = (uint8_t)cam; g_ram[0x1AF2] = (uint8_t)(cam >> 8);
    if (g_ppu && s_rom) fill_margins(m);       /* the jump: no garbage this frame */
}

/* $01:E500: the player is held inside the stock view, camera + 16 .. + 240
 * (X = $1995; 0 = the normal case). With the camera kept m px inside the
 * level, he would never reach its first/last m px: hold him in the wide
 * view instead, never past the level's ends. D = the player's record.
 * Split screen has its own (coop.c). */
static void on_player_clamp(CpuState *cpu, uint32_t pc)
{
    (void)pc;
    int m = s_extra - s_bar;
    if (m <= 0 || MickeyCoopSplit() || MickeyClampIndex(cpu)) return;   /* boss: eased m */
    int cam = rd16(0x1AF1), cmax = rd16(0x1D82);
    int lo = cam + 16 - m, hi = cam + 240 + m;
    if (lo < 16) lo = 16;
    if (hi > cmax + 240) hi = cmax + 240;
    uint32_t a = ((uint32_t)cpu->D + 0x0C) & 0xFFFF;
    int x = rd16(a);
    if (x < lo) x = lo; else if (x > hi) x = hi;
    g_ram[a] = (uint8_t)x; g_ram[a + 1] = (uint8_t)(x >> 8);
    interp_bridge_pre_opcode_redirect(0x01E51Du);   /* SEP #$20 : RTS */
}

/* $02:F21D, the spawner's step (once a frame): it keeps the window's edge
 * buckets in RAM ($1F6E/$1F70), set from the camera only at the level's
 * set-up ($02:F1B0) with the widths above. A saved state (or a window
 * resized in play) keeps the edges of the width it was made with, so a
 * 4:3 state spawns objects at camera + 256..320, inside the wide view.
 * Then run the set-up instead (same entry/exit: RTL): it puts the edges
 * at the current width and spawns what lies between; objects that are
 * already out are skipped by their flag ($7E:C700). */
static uint8_t s_spawn_flags[0x100];
static int s_spawn_rerun;
int MickeyWsSpawnRerun(void) { return s_spawn_rerun; }      /* coop.c: not a new level */
/* $02:F1C0, the set-up's lists are built. It cleared the entries' flags too
 * ($02:F3E4: $7E:C500-$C7FF), "used up for good" (bit 7) included: when the
 * width came back after a fight, the beaten mid-boss spawned again. */
static void on_spawn_lists(CpuState *cpu, uint32_t pc)
{
    (void)cpu; (void)pc;
    if (!s_spawn_rerun) return;
    s_spawn_rerun = 0;
    memcpy(g_ram + 0xC700, s_spawn_flags, sizeof s_spawn_flags);
}
static void on_spawn_step(CpuState *cpu, uint32_t pc)
{
    (void)cpu; (void)pc;
    if (!s_respawn) return;
    s_respawn = 0;
    memcpy(s_spawn_flags, g_ram + 0xC700, sizeof s_spawn_flags);
    s_spawn_rerun = 1;
    interp_bridge_pre_opcode_redirect(0x02F1B0u);
}

/* Before each frame. */
void MickeyWsBeforeFrame(void)
{
    boss_frame();
    if (s_boss ? s_ease_t < EASE_FRAMES : s_ease_t > 0) s_ease_t += s_boss ? 1 : -1;
    {
        int t = s_ease_t * 1000 / EASE_FRAMES;           /* smoothstep, per mille */
        long sm = (long)t * t * (3000 - 2 * t) / 1000000; /* 0..1000 */
        s_bar = s_extra > 0 ? (int)(s_full * sm / 1000) : 0;
        if (s_bar > s_extra) s_bar = s_extra;
    }
    /* a fight keeps the tables as they were; s_full, not s_extra: that is
     * still 0 on the first frame after one */
    if (!s_boss) s_table_extra = ws_on() ? s_full : 0;
    patch_tables(s_table_extra);
    s_level = s_extra > 0 && level_up();
    if (s_level && g_ppu && s_rom) fill_margins(s_extra);
}

/* draw_frame: black margins outside a level, and in a level the columns
 * past its ends (the camera is not kept inside yet, e.g. 1-1's "READY"
 * before the camera code runs: there the margin would show wrapped tiles).
 * Returns 1 if it touched dst (dst NULL: would it). */
int MickeyPageMissing(int x, int y);                 /* coop_split.c */
/* The pages the level lacks, in the margins of a picture taken from camera
 * (cam, camy): the game never shows one, and drew block 0's tiles there
 * (stage $08's shaft, one page wide: a strip of floor and spikes beside
 * it). Black, like past the level's ends. Returns 1 if there is any. */
static int blank_pages(uint8_t *dst, size_t pitch, int fw, int fh, int cam, int camy)
{
    int m = (fw - 256) / 2, any = 0;
    if (camy < 0) camy = 0;
    for (int y = 0; y < 224; ) {
        int yn = 256 - ((camy + y) & 255) + y;       /* to the page's bottom */
        if (yn > 224) yn = 224;
        for (int x = -m; x < 256 + m; ) {
            if (x == 0) { x = 256; continue; }       /* the 4:3 part is the game's */
            int xn = x + 256 - ((cam + x) & 255);
            if (x < 0 && xn > 0) xn = 0;
            if (xn > 256 + m) xn = 256 + m;
            if (MickeyPageMissing(cam + x, camy + y)) {
                any = 1;
                if (dst) for (int k = y; k < yn && k < fh; k++)
                    memset(dst + (size_t)k * pitch + (size_t)(x + m) * 4, 0, (size_t)(xn - x) * 4);
            }
            x = xn;
        }
        y = yn;
    }
    return any;
}
/* The split's two views (coop_view2.c), from their own cameras. */
void MickeyWsBlankView(uint32_t *buf, int fw, int fh, int cam, int camy)
{
    if (fw <= 256 || !s_level || g_ram[0x1D8D]) return;
    int m = (fw - 256) / 2, r = cam + m - rd16(0x1D82);
    if (r > m) r = m;
    if (r > 0) for (int y = 0; y < fh; y++) memset(buf + (size_t)y * fw + fw - r, 0, (size_t)r * 4);
    blank_pages((uint8_t *)buf, (size_t)fw * 4, fw, fh, cam, camy);
}

int MickeyWsBlankMargins(uint8_t *dst, size_t pitch, int fw, int fh)
{
    if (fw <= 256) return 0;
    int pages = 0;
    int m = (fw - 256) / 2, l = m, r = m;
    if (s_level) {
        /* the main layer's camera: what the picture was drawn from ($1AF1
         * can be ahead of it, e.g. moved by on_cam_bounds before streaming) */
        int cam = rd16(LAYER0 + 0x3B), cmax = rd16(0x1D82);
        l = m - cam;                               /* world x < 0 */
        r = cam + m - cmax;                        /* world x > cmax + 256 */
        if (l < 0) l = 0; if (l > m) l = m;
        if (r < 0) r = 0; if (r > m) r = m;
        if (g_ram[0x1D8D]) l = r = 0;             /* boss arenas: as before */
        if (l < s_bar) l = s_bar;                  /* the boss fight's bars (eased) */
        if (r < s_bar) r = s_bar;
        if (!g_ram[0x1D8D]) pages = blank_pages(dst, pitch, fw, fh, cam, rd16(LAYER0 + 0x3F));
        if (!l && !r) return pages;
    }
    if (!dst) return 1;
    for (int y = 0; y < fh; y++) {
        memset(dst + (size_t)y * pitch, 0, (size_t)l * 4);
        memset(dst + (size_t)y * pitch + (size_t)(fw - r) * 4, 0, (size_t)r * 4);
    }
    return 1;
}
