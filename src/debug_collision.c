/* Collision view (F10 menu rows "COLISAO TILES" / "COLISAO PERSONAGENS").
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
    if (MickeyCoopEnabled() && MickeyCoopP2State() && g_ram[0x1F800])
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
