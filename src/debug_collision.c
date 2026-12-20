/* Collision view (menu rows "TILE COLLISION" / "BODY COLLISION").
 *
 * Tiles: the game's point test $01:9E89 (X in $1A, Y in $1C):
 *   block = word $7F:FC00[ ((Y>>8)+1)*$20 & $1E0 | ((X>>8)+1)*2 & $1E ]
 *           (bit 15 set = no block, read as 0)
 *   mt    = word $7F:(block + (Y*2 & $1E0 | X>>3 & $1E))      16x16 metatiles
 *   attr  = byte $7E:C800[mt >> 3]; bit 7 -> $28, low 3 bits pick the
 *           shape handler through $01:BE4D. attr 0 = air.
 * Each visible metatile with attr != 0 is tinted by (attr & 7), outlined
 * brighter when bit 7 is set, and labelled with the attr byte in hex.
 *
 * Bodies: the touch test $03:F95D compares centres and half sizes:
 *   player  centre $17F0/$17F2, half size $17F4/$17F6 (set at $01:E141 from
 *           the pose table $01:C6FD); P2's copy is at $7F:F200 (coop.c CO_G2)
 *   object  centre +$0C/+$0F, half size word pair $00:C171[+$06 * 4]
 *           (read with DB = $00 at $03:F975);
 *           tested only when +$09 bit 6 is set and +$08 bit 7 clear.
 * Objects are the 32 slots at $0490 + n*$50 (+0 != 0 = alive).
 *
 * Drawn into the field before split screen and margins, in the coordinates of
 * the camera $1AF1/$1AF5 (left/top), the picture centred on it. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "common_rtl.h"
#include "snes_overlay_draw.h"

int MickeyCoopEnabled(void);                /* coop.c */
int MickeyWsLevelUp(void);                  /* widescreen.c */
uint8_t *MickeyCoopP2State(void);

static uint16_t r16(uint32_t a) { return (uint16_t)(g_ram[a & 0x1FFFF] | g_ram[(a + 1) & 0x1FFFF] << 8); }

static uint16_t rom16(uint32_t snes)
{
    uint8_t bank = (uint8_t)(snes >> 16); uint16_t a = (uint16_t)snes;
    if (!g_rom || a < 0x8000) return 0;
    size_t o = (size_t)(bank & 0x7F) * 0x8000 + (a - 0x8000);
    return (uint16_t)(g_rom[o] | g_rom[o + 1] << 8);
}

static uint8_t tile_attr(int x, int y)
{
    if (x < 0 || y < 0) return 0;
    unsigned bi = (unsigned)((((y >> 8) + 1) << 5) & 0x1E0) | (unsigned)((((x >> 8) + 1) << 1) & 0x1E);
    uint16_t blk = r16(0x1FC00u + bi);
    if (blk & 0x8000) blk = 0;
    uint16_t off = (uint16_t)(((y << 1) & 0x1E0) | ((x >> 3) & 0x1E));
    uint16_t mt = r16(0x10000u + (uint16_t)(blk + off));
    return g_ram[0xC800u + (mt >> 3)];
}

/* ---- clipped drawing ---------------------------------------------------- */

typedef struct { uint32_t *px; int stride, w, h; } Fb;

static void blend(Fb *f, int x, int y, int w, int h, uint32_t col, int a)
{
    int x1 = x + w, y1 = y + h;
    if (x < 0) x = 0; if (y < 0) y = 0;
    if (x1 > f->w) x1 = f->w; if (y1 > f->h) y1 = f->h;
    uint32_t r = col >> 16 & 255, g = col >> 8 & 255, b = col & 255;
    for (int j = y; j < y1; j++) {
        uint32_t *p = f->px + (size_t)j * f->stride;
        for (int i = x; i < x1; i++) {
            uint32_t d = p[i];
            uint32_t dr = d >> 16 & 255, dg = d >> 8 & 255, db = d & 255;
            dr += (int)(r - dr) * a / 256; dg += (int)(g - dg) * a / 256; db += (int)(b - db) * a / 256;
            p[i] = 0xFF000000u | dr << 16 | dg << 8 | db;
        }
    }
}
static void hline(Fb *f, int x, int y, int w, uint32_t c) { blend(f, x, y, w, 1, c, 256); }
static void vline(Fb *f, int x, int y, int h, uint32_t c) { blend(f, x, y, 1, h, c, 256); }
static void box(Fb *f, int x, int y, int w, int h, uint32_t c)
{
    hline(f, x, y, w, c); hline(f, x, y + h - 1, w, c);
    vline(f, x, y, h, c); vline(f, x + w - 1, y, h, c);
}

/* 3x5 hex digits, so a label fits a 16x16 metatile */
static const uint16_t k_hex[16] = {
    0x7B6F, 0x2C97, 0x73E7, 0x73CF, 0x5BC9, 0x79CF, 0x79EF, 0x7249,
    0x7BEF, 0x7BCF, 0x7BED, 0x6BAE, 0x7927, 0x6B6E, 0x79E7, 0x79E4,
};
static void hex_digit(Fb *f, int x, int y, int v, uint32_t c)
{
    for (int r = 0; r < 5; r++)
        for (int k = 0; k < 3; k++)
            if (k_hex[v & 15] >> (14 - r * 3 - k) & 1) blend(f, x + k, y + r, 1, 1, c, 256);
}
static void hex2(Fb *f, int x, int y, int v, uint32_t c)
{
    blend(f, x - 1, y - 1, 9, 7, 0x000000, 160);
    hex_digit(f, x, y, v >> 4, c); hex_digit(f, x + 4, y, v, c);
}

/* ---- the view ----------------------------------------------------------- */

static const uint32_t k_cls[8] = {
    0xFF4040, 0x40A0FF, 0xFFD040, 0x40FF80, 0xFF40FF, 0x40FFFF, 0xFF9040, 0xB0B0B0,
};

static int in_level(void)
{
    return MickeyWsLevelUp() && g_ram[0x0490] != 0;         /* a level's HUD is up, P1 object exists */
}

static void draw_tiles(Fb *f, int camx, int camy, int e)
{
    int x0 = (camx - e) & ~15, y0 = camy & ~15;
    for (int wy = y0; wy < camy + f->h; wy += 16)
        for (int wx = x0; wx < camx - e + f->w; wx += 16) {
            uint8_t a = tile_attr(wx, wy);
            if (!a) continue;
            int sx = wx - camx + e, sy = wy - camy;
            uint32_t c = k_cls[a & 7];
            blend(f, sx, sy, 16, 16, c, 80);
            box(f, sx, sy, 16, 16, (a & 0x80) ? 0xFFFFFF : c);
            hex2(f, sx + 4, sy + 5, a, 0xFFFFFF);
        }
}

static void body(Fb *f, int cx, int cy, int hw, int hh, int camx, int camy, int e, uint32_t c, int fill)
{
    int sx = cx - hw - camx + e, sy = cy - hh - camy;
    if (fill) blend(f, sx, sy, hw * 2, hh * 2, c, 60);
    box(f, sx, sy, hw * 2, hh * 2, c);
    blend(f, cx - camx + e - 1, cy - camy - 1, 3, 3, c, 256);        /* centre */
}

static void draw_bodies(Fb *f, int camx, int camy, int e)
{
    for (int s = 1; s < 32; s++) {
        uint32_t o = 0x0490u + (uint32_t)s * 0x50;
        if (!g_ram[o]) continue;
        uint16_t id = g_ram[o + 6];
        int hw = (int16_t)rom16(0x00C171u + id * 4), hh = (int16_t)rom16(0x00C173u + id * 4);
        int x = r16(o + 0x0C), y = r16(o + 0x0F);
        int live = (g_ram[o + 9] & 0x40) && !(g_ram[o + 8] & 0x80);
        if (hw <= 0 || hh <= 0 || hw > 128 || hh > 128) { hw = hh = 2; live = 0; }
        body(f, x, y, hw, hh, camx, camy, e, live ? 0xFF3030 : 0x808080, live);
    }
    /* players: hitbox globals, P2's copy at $7F:F200 */
    body(f, r16(0x17F0), r16(0x17F2), r16(0x17F4), r16(0x17F6), camx, camy, e, 0x30FF30, 1);
    if (MickeyCoopEnabled() && MickeyCoopP2State() && g_ram[0x1EE00])   /* coop CO_ACTIVE */
        body(f, r16(0x1F200), r16(0x1F202), r16(0x1F204), r16(0x1F206), camx, camy, e, 0xFF80FF, 1);
}

void MickeyCollisionDraw(uint8_t *dst, size_t pitch, int fw, int fh, int tiles, int bodies)
{
    if ((!tiles && !bodies) || !in_level()) return;
    Fb f = { (uint32_t *)dst, (int)(pitch / 4), fw, fh };
    int camx = r16(0x1AF1), camy = r16(0x1AF5), e = (fw - 256) / 2;
    if (tiles) draw_tiles(&f, camx, camy, e);
    if (bodies) draw_bodies(&f, camx, camy, e);
}

/* ---- camera bounds view (menu row "CAMERA BOUNDS") -------------------
 * Camera (left/top) $1AF1/$1AF5, clamped to 0..$1D82 / 0..$1D84 at $01:C565,
 * so the level spans 0..$1D82+256 x 0..$1D84+224. Rooms: 256-px pages with a
 * negative word in BG1's page table $7F:FC22 (16 a row) are never shown
 * (coop.c cam_rooms). Drawn: page grid, missing pages shaded, level ends,
 * the stock 4:3 view, P2's split camera, and a minimap of the whole level. */
int MickeyCoopCam2(int *cx, int *cy);       /* coop.c: 1 when P2's split camera is live */
int MickeyCoopLockPending(void);            /* coop.c */

static int page_gone(int x, int y)
{
    if (x < 0 || y < 0 || x >= 16 * 256 || y >= 16 * 256) return 1;
    uint32_t i = 0x1FC22u + (uint32_t)(((y >> 3) & 0x1E0) | ((x >> 7) & 0x1E));
    return (g_ram[i + 1] & 0x80) != 0;
}

static void text(Fb *f, int x, int y, const char *s, uint32_t c)
{
    blend(f, x - 2, y - 2, (int)strlen(s) * 8 + 3, 11, 0x000000, 170);
    snes_ovl_draw_text(f->px, f->stride, f->h, x, y, s, 0xFF000000u | c, 1);
}

void MickeyCameraDraw(uint8_t *dst, size_t pitch, int fw, int fh)
{
    if (!in_level()) return;
    Fb f = { (uint32_t *)dst, (int)(pitch / 4), fw, fh };
    int camx = r16(0x1AF1), camy = r16(0x1AF5), e = (fw - 256) / 2;
    int xm = r16(0x1D82), ym = r16(0x1D84);
    int lw = xm + 256, lh = ym + 224;
#define SX(wx) ((wx) - camx + e)
#define SY(wy) ((wy) - camy)

    /* pages in view: shade the missing ones, outline the grid */
    for (int py = camy & ~255; py < camy + fh; py += 256)
        for (int px = (camx - e) & ~255; px < camx - e + fw; px += 256) {
            if (px < 0 || py < 0) continue;
            if (page_gone(px, py)) blend(&f, SX(px), SY(py), 256, 256, 0xFF0000, 60);
            vline(&f, SX(px), SY(py), 256, 0x808080);
            hline(&f, SX(px), SY(py), 256, 0x808080);
        }
    /* level ends */
    uint32_t ye = 0xFFE040;
    blend(&f, SX(0) - 1, 0, 3, fh, ye, 256);
    blend(&f, SX(lw) - 1, 0, 3, fh, ye, 256);
    blend(&f, 0, SY(0) - 1, fw, 3, ye, 256);
    blend(&f, 0, SY(lh) - 1, fw, 3, ye, 256);
    /* stock 4:3 view */
    box(&f, e, 0, 256, fh, 0x40E0FF);

    int c2x, c2y, cam2 = MickeyCoopCam2(&c2x, &c2y);
    if (cam2) box(&f, SX(c2x) - e, SY(c2y), fw, fh, 0xFF80FF);

    /* minimap, top right */
    int mw = 96, mh = lh * mw / (lw ? lw : 1);
    if (mh > 64) { mh = 64; mw = lw * mh / (lh ? lh : 1); }
    if (mw < 8) mw = 8; if (mh < 8) mh = 8;
    int mx = fw - mw - 6, my = 6;
#define MX(wx) (mx + (int)((long)(wx) * mw / lw))
#define MY(wy) (my + (int)((long)(wy) * mh / lh))
    blend(&f, mx - 1, my - 1, mw + 2, mh + 2, 0x000000, 190);
    for (int py = 0; py < lh; py += 256)
        for (int px = 0; px < lw; px += 256)
            if (page_gone(px, py)) blend(&f, MX(px), MY(py), MX(px + 256) - MX(px), MY(py + 256) - MY(py), 0xFF0000, 120);
    box(&f, mx - 1, my - 1, mw + 2, mh + 2, ye);
    box(&f, MX(camx - e), MY(camy), MX(camx - e + fw) - MX(camx - e) + 1, MY(camy + fh) - MY(camy) + 1, 0x40E0FF);
    if (cam2) box(&f, MX(c2x - e), MY(c2y), MX(c2x - e + fw) - MX(c2x - e) + 1, MY(c2y + fh) - MY(c2y) + 1, 0xFF80FF);
    blend(&f, MX(r16(0x17F0)) - 1, MY(r16(0x17F2)) - 1, 3, 3, 0x30FF30, 256);
    if (MickeyCoopEnabled() && MickeyCoopP2State() && g_ram[0x1EE00])   /* coop CO_ACTIVE */
        blend(&f, MX(r16(0x1F200)) - 1, MY(r16(0x1F202)) - 1, 3, 3, 0xFF80FF, 256);

    char buf[48];
    snprintf(buf, sizeof buf, "CAM %d,%d MAX %d,%d", camx, camy, xm, ym);
    text(&f, 6, fh - 24, buf, 0x40E0FF);
    if (cam2) { snprintf(buf, sizeof buf, "CAM2 %d,%d", c2x, c2y); text(&f, 6, fh - 12, buf, 0xFF80FF); }
    if (MickeyCoopLockPending()) text(&f, fw - 90, my + mh + 6, "CAMERA LOCK", 0xFF4040);
#undef SX
#undef SY
#undef MX
#undef MY
}

/* ---- spawn points / scene triggers (menu rows "SPAWN POINTS", "SCENE TRIGGERS")
 * The level's object list is read by the spawner ($02:F1B0 / $02:F21D):
 *   word $02:DDF0 + stage*2 ($02AD)  -> offset Y;  byte $02:DDF0+Y = count N;
 *   entry i (6 bytes) at $02:DDF0 + Y + 1 + i*6:
 *     +0 object type (class)      +1 low 5 bits -> object +$07, bit 0 forced on in the flag
 *     +2/+3 X (14 bits), +3 bits 6-7 = difficulty (spawns when <= $0018)
 *     +4/+5 Y (14 bits)
 *   state byte $7E:C700 + i + 1: bit 0 = spawned (cleared again when the
 *   object leaves range), bit 7 = used up for good; the spawner skips both.
 * The spawner's window is $1F70*32 .. $1F6E*32 in X and $1F6A .. $1F6C in Y.
 * Entries whose class has a zero hitbox ($00:C171 table) are scenery logic
 * (boss / mid-boss controllers, cutscene starters, doors...): drawn as
 * triggers; the rest are enemies and pickups. */
static uint8_t rom8(uint32_t snes)
{
    uint8_t bank = (uint8_t)(snes >> 16); uint16_t a = (uint16_t)snes;
    if (!g_rom || a < 0x8000) return 0;
    return g_rom[(size_t)(bank & 0x7F) * 0x8000 + (a - 0x8000)];
}

static void draw_spawns(Fb *f, int camx, int camy, int e, int want_enemy, int want_trigger)
{
    uint32_t tab = 0x02DDF0u + (uint32_t)(g_ram[0x02AD] * 2);
    uint16_t y0 = (uint16_t)(rom8(tab) | rom8(tab + 1) << 8);
    if (y0 < 0x20) return;
    uint32_t base = 0x02DDF0u + y0;
    int n = rom8(base);
    int diff = g_ram[0x0018], shown_e = 0, shown_t = 0;

    if (want_enemy) {                                        /* the spawner's window */
        int wx0 = r16(0x1F70) * 32, wx1 = r16(0x1F6E) * 32 + 32;
        int wy0 = (int16_t)r16(0x1F6A), wy1 = (int16_t)r16(0x1F6C);
        box(f, wx0 - camx + e, wy0 - camy, wx1 - wx0, wy1 - wy0, 0xFF9020);
    }
    for (int i = 0; i < n; i++) {
        uint32_t en = base + 1 + (uint32_t)i * 6;
        uint8_t type = rom8(en), b3 = rom8(en + 3);
        int x = rom8(en + 2) | (b3 & 0x3F) << 8;
        int y = rom8(en + 4) | (rom8(en + 5) & 0x3F) << 8;
        int hw = (int16_t)rom16(0x00C171u + type * 4), hh = (int16_t)rom16(0x00C173u + type * 4);
        int trig = hw == 0 && hh == 0;
        if (trig ? !want_trigger : !want_enemy) continue;
        int sx = x - camx + e, sy = y - camy;
        if (sx < -16 || sy < -16 || sx > f->w + 16 || sy > f->h + 16) continue;
        uint8_t st = g_ram[0xC700u + i + 1];
        uint32_t c;
        if (st & 0x80)               c = 0x909090;           /* used up */
        else if ((b3 >> 6) > diff)   c = 0x703030;           /* wrong difficulty */
        else if (st & 1)             c = trig ? 0x40FFFF : 0x40FF40;   /* spawned now */
        else                         c = trig ? 0xFF40FF : 0xFFE040;   /* waiting */
        if (trig) {                                          /* diamond */
            blend(f, sx - 1, sy - 4, 3, 9, c, 256); blend(f, sx - 4, sy - 1, 9, 3, c, 256);
        } else box(f, sx - 3, sy - 3, 7, 7, c);
        hex2(f, sx - 4, sy - 13, type, c);
        if (trig) shown_t++; else shown_e++;
    }
    char buf[48];
    snprintf(buf, sizeof buf, "STAGE %02X ENT %d  DIFF %d", g_ram[0x02AD], n, diff);
    text(f, 6, f->h - 36, buf, 0xFFFFFF);
    snprintf(buf, sizeof buf, "ON SCREEN: ENEMY %d TRIG %d", shown_e, shown_t);
    text(f, 6, f->h - 48, buf, 0xFFFFFF);
    text(f, 6, f->h - 60, want_trigger && !want_enemy ? "MAGENTA WAIT  CYAN LIVE  GREY USED"
                                                       : "YELLOW WAIT  GREEN LIVE  GREY USED", 0xB0B0B0);
}

void MickeySpawnDraw(uint8_t *dst, size_t pitch, int fw, int fh, int enemies, int triggers)
{
    if ((!enemies && !triggers) || !in_level()) return;
    Fb f = { (uint32_t *)dst, (int)(pitch / 4), fw, fh };
    draw_spawns(&f, r16(0x1AF1), r16(0x1AF5), (fw - 256) / 2, enemies, triggers);
}
