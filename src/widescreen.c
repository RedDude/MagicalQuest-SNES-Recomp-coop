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
 * [$0B:id + quarter]. The left tracker is 2 columns left of the camera, the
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

static int ws_on(void)
{
    if (s_force >= 0) return s_force > 0;
    if (s_on < 0) s_on = snes_mod_runtime_feature_enabled_c(WS_PKG, "widescreen");
    return s_on;
}

static void on_spawn_init(CpuState *cpu, uint32_t pc);
void MickeyWsOnRomLoaded(const uint8_t *rom, size_t size)
{
    s_rom = rom; s_rom_size = size;
    const char *v = getenv("MQ_WS");
    if (v && *v) s_force = atoi(v) > WS_MAX ? WS_MAX : atoi(v);
    if (ws_on()) {
        interp_bridge_add_pre_opcode_hook(0x02F1B0u, on_spawn_init);
        fprintf(stderr, "widescreen: enabled\n");
    }
}

/* prepare_frame: the frame width for this window. */
int MickeyWsFrameWidth(int drawable_w, int drawable_h)
{
    int extra = 0;
    if (s_force >= 0) extra = s_force;
    else if (ws_on() && drawable_w > 0 && drawable_h > 0) {
        /* 224 lines of 8:7 pixels: width in pixels = 224 * aspect * 7/8 */
        double w = 224.0 * drawable_w / drawable_h * 7.0 / 8.0;
        extra = (int)((w - 256.0) / 2.0);
        if (extra > WS_MAX) extra = WS_MAX;
        if (extra < 8) extra = 0;
        extra &= ~1;
    }
    s_extra = extra;
    return 256 + 2 * extra;
}

/* Visible margin in a level (0 elsewhere); coop.c widens its screen bounds. */
int MickeyWsExtra(void) { return s_level ? s_extra : 0; }

static uint16_t rd16(uint32_t a) { return (uint16_t)(g_ram[a] | g_ram[a + 1] << 8); }

/* A level is up when the BG3 HUD buffer ($7E:D800, $40 bytes a row) has the
 * stock face (row 1, col 18) or the co-op HUD's frame (row 1, col 1). */
static int level_up(void)
{
    uint16_t stock = rd16(0xD800 + 0x40 + 18 * 2), coop = rd16(0xD800 + 0x40 + 1 * 2);
    return stock == 0x206C || coop == 0x2064;
}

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

static void fill_margins(int extra)
{
    int cols = (extra + 7) / 8 + 1;          /* past the trackers' own column */
    for (int l = 0; l < 2; l++) {
        uint32_t layer = LAYER0 + (uint32_t)l * LAYER_SZ;
        if (!g_ram[layer + 0x4F]) continue;
        int n = rd16(layer + 0x28);
        if (n <= 0 || n > 32) continue;
        Tracker t;
        tr_load(&t, layer + 0x0A);              /* right */
        for (int k = 0; k <= cols; k++) { build_column(&t, layer, n); step_right(&t); }
        tr_load(&t, layer + 0x00);              /* left */
        for (int k = 0; k <= cols; k++) { build_column(&t, layer, n); step_left(&t); }
    }
}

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
    uint16_t cx = (uint16_t)(rd16(0x1AF1) + 0x80), cy = (uint16_t)(rd16(0x1AF5) + 0x80);
    g_ram[0x1DBC] = (uint8_t)cx; g_ram[0x1DBD] = (uint8_t)(cx >> 8);
    g_ram[0x1DBE] = (uint8_t)cy; g_ram[0x1DBF] = (uint8_t)(cy >> 8);
}

/* Before each frame. */
void MickeyWsBeforeFrame(void)
{
    patch_tables(ws_on() ? s_extra : 0);
    s_level = s_extra > 0 && level_up();
    if (s_level && g_ppu && s_rom) fill_margins(s_extra);
}

/* draw_frame: black margins outside a level. Returns 1 if it touched dst. */
int MickeyWsBlankMargins(uint8_t *dst, size_t pitch, int fw, int fh)
{
    if (s_level || fw <= 256) return 0;
    if (!dst) return 1;
    int m = (fw - 256) / 2;
    for (int y = 0; y < fh; y++) {
        memset(dst + (size_t)y * pitch, 0, (size_t)m * 4);
        memset(dst + (size_t)y * pitch + (size_t)(fw - m) * 4, 0, (size_t)m * 4);
    }
    return 1;
}
