/* Co-op mod, P2's view: the field drawn a second time from her camera (split out of coop.c).
 * Shared declarations: coop_internal.h. */
#include "coop_internal.h"

/* ---- P2's view ----------------------------------------------------------
 * After the game's frame is drawn (end_sim_frame), the field is drawn once
 * more into s_v2buf from P2's camera (cam2_pos): the PPU and DMA are saved,
 * each scrolling layer's tilemap is rewritten around that camera from the
 * level's block map (the same data the game streams, see widescreen.c), its
 * scroll is moved by the cameras' difference (the parallax layer by its own
 * ratio), the OAM and the extra objects (P2's skin) are moved the same way,
 * the frame's raster journal is replayed, and everything is put back. */

size_t s_v2_romsz;

static int s_v2bg[2], s_v2dh[2], s_v2dv[2];
static int s_v2orgh[4], s_v2orgv[4], s_v2wrh[4], s_v2wrv[4];

static uint16_t v2_rom16(uint8_t bank, uint16_t addr)
{
    if (addr < 0x8000 || !g_rom) return 0;
    size_t o = (size_t)(bank & 0x7F) * 0x8000 + (addr - 0x8000);
    return o + 1 < s_v2_romsz ? (uint16_t)(g_rom[o] | g_rom[o + 1] << 8) : 0;
}

/* Index of block (0, 0) in the block table, from the left column tracker
 * (2 columns left of the layer's camera, 1 row above it). */
static int v2_base_blk(uint32_t layer, int lcx, int lcy)
{
    uint16_t blk = rd16(layer + 2), off = rd16(layer + 4), q = rd16(layer + 8);
    int xin = (off & 0x1F) / 2 * 16 + ((q & 2) ? 8 : 0);
    int yin = ((off >> 5) & 15) * 16 + ((q & 4) ? 8 : 0);
    int bx = (lcx - 16 - xin + 128) >> 8, by = (lcy - 8 - yin + 128) >> 8;
    return (int)blk - by * 0x20 - bx * 2;
}

static uint16_t v2_tile(uint32_t layer, int base, int px, int py)
{
    if (px < 0) { int wb = MickeyWsLayerBlocks(layer); if (wb <= 0) return 0; px += wb * 256; }   /* wrapped */
    if (px < 0 || py < 0) return 0;
    uint8_t bank = g_ram[layer + 0x4C];
    uint32_t wbank = (g_ram[layer + 0x46] & 1) ? 0x10000u : 0;
    int bi = base + (py >> 8) * 0x20 + (px >> 8) * 2;
    uint16_t blk = rd16((0x1FC00u + (uint32_t)(bi & 0x3FF)) & 0x1FFFF);
    if (blk & 0x8000) blk = 0;
    uint16_t off = (uint16_t)(((py >> 4) & 15) * 0x20 + ((px >> 4) & 15) * 2);
    uint16_t mt = (uint16_t)(rd16((wbank + (uint16_t)(blk + off)) & 0x1FFFF) | 0x8000);
    return v2_rom16(bank, (uint16_t)(mt + ((px & 8) ? 2 : 0) + ((py & 8) ? 4 : 0)));
}

static void v2_scroll(void)
{
    for (int l = 0; l < 2; l++) {
        int i = s_v2bg[l];
        if (i < 0) continue;
        int h = g_ppu->hScroll[i], v = g_ppu->vScroll[i];
        if (h != s_v2wrh[i]) s_v2orgh[i] = h;          /* a new value from the journal */
        if (v != s_v2wrv[i]) s_v2orgv[i] = v;
        s_v2wrh[i] = g_ppu->hScroll[i] = (uint16_t)((s_v2orgh[i] + s_v2dh[l]) & 0x3FF);
        s_v2wrv[i] = g_ppu->vScroll[i] = (uint16_t)((s_v2orgv[i] + s_v2dv[l]) & 0x3FF);
    }
}

/* BG3 (the HUD) hidden on the HUD's lines of the extra views */
static uint8_t s_v2mask;
static void v2_hud_mask(unsigned line)
{
    g_snes_ppu_dbg_layer_mask = line < SPLIT_HUD_H ? (uint8_t)(s_v2mask & ~4) : s_v2mask;
}

static void v2_observer(const struct Ppu *pp, unsigned line, void *ctx)
{
    (void)pp; (void)ctx;
    v2_scroll();
    v2_hud_mask(line + 1);
}

static void v1_observer(const struct Ppu *pp, unsigned line, void *ctx)
{
    (void)pp; (void)ctx;
    v2_hud_mask(line + 1);
}

static const uint16_t k_b2cam[6] = { 0x1AF1, 0x1AF5, 0x1DB5, 0x1DB9, 0x1DBC, 0x1DBE };
static uint8_t s_spr1[SPR_LEN], s_spr2[2][SPR_LEN], s_b2ram[0x10 + 4];
static uint16_t s_b2cam[6];
static int s_spr2_n[2], s_spr2_cur;
static int s_spr2_d[2][2];                  /* camera difference (P2 - P1) each build used */
static int s_spr2_pend[2];
static int s_spr2_sx[2], s_spr2_sxp;         /* P2's x in her view each build used */
static int s_spr2_c[2][2], s_spr2_cp[2];    /* P2's screen origin ($1DB5/$1DB9) each build used */
int MickeyCoopV2NextBuf(void) { return s_spr2_cur ^ 1; }
void on_build_done(CpuState *c, uint32_t pc)
{
    (void)c; (void)pc;
    if (s_build2) {
        int k = s_spr2_cur ^ 1;
        memcpy(s_spr2[k], g_ram + OAM_BUF, SPR_LEN);
        s_spr2_n[k] = 1; s_spr2_cur = k;
        s_spr2_d[k][0] = s_spr2_pend[0]; s_spr2_d[k][1] = s_spr2_pend[1];
        s_spr2_sx[k] = s_spr2_sxp;
        s_spr2_c[k][0] = s_spr2_cp[0]; s_spr2_c[k][1] = s_spr2_cp[1];
        memcpy(g_ram + OAM_BUF, s_spr1, SPR_LEN);
        memcpy(g_ram + 0x0400, s_b2ram, 0x10);
        memcpy(g_ram + 0x0046, s_b2ram + 0x10, 4);
        for (int i = 0; i < 6; i++) wr16(k_b2cam[i], s_b2cam[i]);
        s_build2 = 0;
        fp_end(FP_BUILD2, 1);
        return;
    }
    if (!s_split || !s_split_view || !cam2_on()) { s_spr2_n[0] = s_spr2_n[1] = 0; return; }   /* one view: no second build */
    static int last_frame = -1;            /* once a frame (the hook can fire again here) */
    if (last_frame == snes_frame_counter) return;
    last_frame = snes_frame_counter;
    memcpy(s_spr1, g_ram + OAM_BUF, SPR_LEN);
    memcpy(s_b2ram, g_ram + 0x0400, 0x10);
    memcpy(s_b2ram + 0x10, g_ram + 0x0046, 4);
    for (int i = 0; i < 6; i++) s_b2cam[i] = rd16(k_b2cam[i]);
    int cx, cy;
    cam2_pos(&cx, &cy);
    int dx = cx - s_b2cam[0], dy = cy - s_b2cam[1];
    s_spr2_pend[0] = dx; s_spr2_pend[1] = dy;
    s_spr2_cp[0] = (uint16_t)(s_b2cam[2] + dx); s_spr2_cp[1] = (uint16_t)(s_b2cam[3] + dy);
    s_spr2_sxp = (int16_t)(rd16(CO_REC + 0x0C) - (uint16_t)(s_b2cam[2] + dx));
    for (int i = 0; i < 6; i++) wr16(k_b2cam[i], (uint16_t)(s_b2cam[i] + ((i & 1) ? dy : dx)));
    /* $01:91A6, the buffer's reset */
    wr16(0x040D, 0); wr16(0x0408, 0); wr16(0x040A, 0);
    wr16(0x0048, 8); wr16(0x0046, 0);
    memset(g_ram + 0xFC80, 0, 0x20);
    wr16(0x0403, 0x0080);
    s_build2 = 1;
    fp_begin(FP_BUILD2);
    redirect(0x018535);
}

/* $01:9193, the sprite build's "not on screen" branch (clears +$08 bit
 * $4000; the object code kills an object without it, $03:91E1 etc.): the
 * build for P2's view only adds to what P1's view found on screen. */
void on_offscreen(CpuState *c, uint32_t pc) { (void)c; (void)pc; if (s_build2) redirect(0x01919A); }

/* A changed block (broken, collected) is put in the block map ($7F) and its
 * metatile queued for VRAM: $01:AB71 / $01:ABA5 add an entry at $1EBF + X
 * (count $1F5F, NMI $00:873D) with the tilemap address from $01:C091 of the
 * world position $1A/$1C, never checking the screen. The 64x32 tilemap only
 * holds the part around P1's camera, so a block P2 changes far away (her
 * half of the split) wraps onto columns or rows P1 sees: garbage in
 * Mickey's view. At the STA $1F5F ($01:ABA1 / $01:ABE3, A = X + 10) the
 * entry is dropped when the block is outside the part P1's streaming
 * keeps; the map has it, so the streaming and P2's view draw it. */
void on_blk_queue(CpuState *c, uint32_t pc)
{
    (void)pc;
    if (!s_coop_on) return;
    int e = MickeyWsExtra();
    int cx = rd16(0x1AF1), cy = rd16(0x1AF5);
    int x = (int16_t)rd16(0x001A) & ~15, y = (int16_t)rd16(0x001C) & ~15;
    int xl = cx - e - 32, xh = cx + 256 + e + 32, yl = cy - 16, yh = cy + 240;
    if (xh - xl > 512) xh = xl + 512;
    if (x + 16 > xl && x < xh && y + 16 > yl && y < yh) return;
    c->A = (uint16_t)(c->X & 0xFFFF);      /* count unchanged: entry dropped */
}

static int s_v2sx_pend;
void MickeyCoopView2Render(void)
{
    if (s_split_view && mid_pass()) return;   /* lag frame mid-pass: keep last frame's views */
    s_v2ok = 0;
    s_v1ok = 0;
    if (!s_split || !s_split_view || !cam2_on() || !in_view(0) || !g_ppu || !g_snes || !g_snes->dma) return;
    int e = g_ppu->extraLeftRight, fw = 256 + 2 * e, fh = 224;
    if (fw > 1024) return;
    if (!s_v2buf) s_v2buf = (uint32_t *)calloc((size_t)1024 * 240, 4);
    if (!s_v2buf) return;
    if (!s_v1buf) s_v1buf = (uint32_t *)calloc((size_t)1024 * 240, 4);
    if (!s_v1buf) return;
    int cx, cy;
    cam2_pos(&cx, &cy);
    int c1x = rd16(0x1AF1), c1y = rd16(0x1AF5);
    int dx = cx - c1x, dy = cy - c1y;
    /* What the PPU shows now (scroll and OAM) was set at the last NMI from
     * the frame before's cameras, and P2's sprites were built with that
     * frame's difference: shift the layers by the same one, or every pixel
     * P1's camera moved in a frame shows up as jitter in P2's view. */
    {
        int prev = s_spr2_cur ^ 1;
        int sx2 = s_split_b - dx;
        if (s_spr2_n[prev]) { dx = s_spr2_d[prev][0]; dy = s_spr2_d[prev][1]; sx2 = s_spr2_sx[prev]; }
        s_v2sx_pend = sx2;
    }

    static Ppu save;
    static uint8_t dsave[sizeof(Dma)];
    memcpy(&save, g_ppu, sizeof(Ppu));
    memcpy(dsave, g_snes->dma, sizeof(Dma));
    s_v2mask = g_snes_ppu_dbg_layer_mask;

    /* P1's view again, without the HUD (BG3 and the HUD faces) */
    static PpuExtraObject xo1[64];
    size_t n1 = 0;
    for (size_t i = 0; i < g_ppu->extraObjectCount && n1 < 64; i++)
        if (!MickeyCoopSkinIsHud(&g_ppu->extraObjects[i])) xo1[n1++] = g_ppu->extraObjects[i];
    g_ppu->extraObjects = n1 ? xo1 : NULL;
    g_ppu->extraObjectCount = n1;
    PpuBeginDrawing(g_ppu, (uint8_t *)s_v1buf, (size_t)fw * 4, save.renderFlags);
    v2_hud_mask(0);
    snes_beam_frame_driver_draw_ppu_frame_observed(v1_observer, NULL);
    memcpy(g_ppu, &save, sizeof(Ppu));
    memcpy(g_snes->dma, dsave, sizeof(Dma));

    /* the scrolling layers: tiles around P2's camera, scroll deltas */
    for (int l = 0; l < 2; l++) {
        uint32_t layer = 0x1AB6u + (uint32_t)l * 0x156u;
        s_v2bg[l] = -1;
        if (!g_ram[layer + 0x4F]) continue;
        uint16_t vbase = rd16(layer + 0x2E);
        for (int i = 0; i < 4; i++)
            if (((g_ppu->bgXsc[i] & 0xFC) << 8) == vbase) s_v2bg[l] = i;
        if (s_v2bg[l] < 0) continue;
        int lcx = rd16(layer + 0x3B), lcy = rd16(layer + 0x3F);
        int ldx = c1x ? (int)((long)dx * lcx / c1x) : dx;   /* parallax ratio */
        int ldy = c1y ? (int)((long)dy * lcy / c1y) : dy;
        if (l != 0) {
            /* The far layer's scroll comes from a raster table the game
             * builds with this frame's camera (the near layer's register is
             * from the frame before's): P2's own parallax position from her
             * camera now, minus P1's. The ratio rounded to 1/256, so the
             * layer's whole-pixel camera does not make it wobble. */
            int rx = c1x ? (int)(((long)lcx * 256 + c1x / 2) / c1x) : 256;
            int ry = c1y ? (int)(((long)lcy * 256 + c1y / 2) / c1y) : 256;
            ldx = (int)(((long)cx * rx) >> 8) - lcx;
            ldy = (int)(((long)cy * ry) >> 8) - lcy;
        }
        if (l == 0) { ldx = dx; ldy = dy; }
        s_v2dh[l] = ldx; s_v2dv[l] = ldy;
        int base = v2_base_blk(layer, lcx, lcy);
        int x0 = ((lcx + ldx - e - 16) & ~7), x1 = lcx + ldx + 256 + e + 16;
        int y0 = ((lcy + ldy - 8) & ~7), y1 = lcy + ldy + 232;
        for (int py = y0; py < y1; py += 8)
            for (int px = x0; px < x1; px += 8) {
                if (py < 0) continue;
                int tx = (px >> 3) & 63, ty = py >> 3;
                uint16_t a = (uint16_t)(vbase + (ty & 31) * 32 + (tx & 31) + ((tx & 32) ? 0x400 : 0));
                g_ppu->vram[a & 0x7FFF] = v2_tile(layer, base, px, py);
            }
    }
    for (int i = 0; i < 4; i++) s_v2wrh[i] = s_v2wrv[i] = -1;

    /* sprites: the game's own build from P2's camera (on_build_done), the
     * frame before's copy (what the OAM holds now); else P1's moved */
    int prev = s_spr2_cur ^ 1;
    if (s_spr2_n[prev]) {
        memcpy(g_ppu->oam, s_spr2[prev], 0x200);
        memcpy(g_ppu->highOam, s_spr2[prev] + 0x200, 0x20);
    } else for (int sl = 0; sl < 128; sl++) {
        uint16_t pos = g_ppu->oam[sl * 2];
        int sh = (sl & 3) * 2;
        uint8_t *hi = &g_ppu->highOam[sl >> 2];
        int x = (pos & 0xFF) | ((*hi >> sh) & 1) << 8, y = pos >> 8;
        if (x >= 256) x -= 512;
        if (y >= 0xE0) continue;                      /* hidden */
        int nx = x - dx, ny = y - dy;
        if (nx < -64 || nx > 255 || ny < -32 || ny >= 0xE0) { g_ppu->oam[sl * 2] = (uint16_t)((pos & 0xFF) | 0xF000); continue; }
        g_ppu->oam[sl * 2] = (uint16_t)((nx & 0xFF) | (ny & 0xFF) << 8);
        *hi = (uint8_t)((*hi & ~(1 << sh)) | ((nx >> 8) & 1) << sh);
    }
    /* virtual-block sprites (coop_vblk.c): this view's own build's, else
     * P1's moved like the rest */
    static PpuExtraObject xo[64 + 96];
    const PpuExtraObject *vb2;
    size_t nvb2 = s_spr2_n[prev] ? MickeyCoopVblkView2(&vb2) : 0;
    size_t nxo = 0;
    for (size_t j = 0; j < g_ppu->extraObjectCount && nxo < 64; j++) {
        if (s_spr2_n[prev] && (MickeyCoopVblkIsView1(&g_ppu->extraObjects[j]) || MickeyCoopFxIsView1(&g_ppu->extraObjects[j]))) continue;
        size_t i = nxo++;
        xo[i] = g_ppu->extraObjects[j];
        int scx, scy;
        if (s_spr2_n[prev] && MickeyCoopSkinP2Cam(&xo[i], &scx, &scy)) {
            /* P2's body: from the camera it was latched with to the one
             * this view's build used (P1's may have moved in between) */
            xo[i].x += (int16_t)(scx - s_spr2_c[prev][0]);
            xo[i].y += (int16_t)(scy - s_spr2_c[prev][1]);
        } else if (!MickeyCoopSkinIsHud(&xo[i])) { xo[i].x -= dx; xo[i].y -= dy; }
        else xo[i].y = -1000;                         /* the HUD faces: not in this view */
    }
    for (size_t i = 0; i < nvb2 && nxo < 64 + 96; i++) xo[nxo++] = vb2[i];
    if (s_spr2_n[prev]) {                         /* her costume effects in this view's build */
        const PpuExtraObject *fx2;
        size_t nfx2 = MickeyCoopFxView2(prev, &fx2);
        for (size_t i = 0; i < nfx2 && nxo < 64 + 96; i++) xo[nxo++] = fx2[i];
    }
    g_ppu->extraObjects = nxo ? xo : NULL;
    g_ppu->extraObjectCount = nxo;

    PpuBeginDrawing(g_ppu, (uint8_t *)s_v2buf, (size_t)fw * 4, save.renderFlags);
    v2_scroll();
    v2_hud_mask(0);
    snes_beam_frame_driver_draw_ppu_frame_observed(v2_observer, NULL);
    g_snes_ppu_dbg_layer_mask = s_v2mask;

    memcpy(g_ppu, &save, sizeof(Ppu));
    memcpy(g_snes->dma, dsave, sizeof(Dma));
    /* same cameras as the pixels: the near layer's (P1), plus her shift */
    int l0x = rd16(0x1AB6 + 0x3B), l0y = rd16(0x1AB6 + 0x3F);
    MickeyWsBlankView(s_v1buf, fw, fh, l0x, l0y);
    MickeyWsBlankView(s_v2buf, fw, fh, l0x + dx, l0y + dy);
    s_v1ok = 1; s_v1cx = c1x; s_v1cy = c1y;
    s_v2ok = 1; s_v2w = fw; s_v2dx = dx; s_v2dy = dy; s_v2sx = s_v2sx_pend;
}
