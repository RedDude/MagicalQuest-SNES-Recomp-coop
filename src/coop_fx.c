/* Co-op mod, P2's costume effects drawn natively, the event pass and the distance balloon (split out of coop.c).
 * Shared declarations: coop_internal.h. */
#include "coop_internal.h"

uint16_t s_fx_pal[4][16];
uint16_t s_fx_pal_dst[4], s_fx_pal_n[4];
uint8_t  s_fx_tiles[4][4][8];
int      s_fx_ntiles[4];
int      s_fx_ok;
static uint16_t s_fx_vram[4][0x400];   /* VRAM words $6200-$65FF as costume c loads them */

void fx_capture(const uint8_t *rom, size_t size)
{
#define ROFF(b, pc) ((size_t)((b) & 0x7F) * 0x8000 + ((pc) - 0x8000))
    if (size < ROFF(0x1F, 0xFFFF)) return;
    for (int c = 0; c < 4; c++) {
        size_t t = ROFF(0x1F, 0xE15A) + (size_t)(c + 0x2D) * 6;
        uint16_t src = (uint16_t)(rom[t] | rom[t + 1] << 8), n = (uint16_t)(rom[t + 2] | rom[t + 3] << 8);
        uint16_t dst = (uint16_t)(rom[t + 4] | rom[t + 5] << 8);
        if (n > 16 || dst > 0x1E0) return;
        s_fx_pal_n[c] = n; s_fx_pal_dst[c] = dst;
        for (int i = 0; i < n; i++) {
            size_t a = ROFF(0x1F, 0xE15A) + src + (size_t)i * 2;
            s_fx_pal[c][i] = (uint16_t)(rom[a] | rom[a + 1] << 8);
        }
        s_fx_ntiles[c] = 0;
        if (!c) continue;
        uint8_t y = rom[ROFF(0x00, 0xC6CD) + c];
        for (int k = 0; k < 4; k++) {
            const uint8_t *e = rom + ROFF(0x00, 0xC6CE) + y + k * 8;
            memcpy(s_fx_tiles[c][k], e, 8);
            s_fx_ntiles[c]++;
            uint16_t v = (uint16_t)(e[0] | e[1] << 8), src = (uint16_t)(e[2] | e[3] << 8);
            unsigned bank = e[4], n = (unsigned)(e[5] | e[6] << 8);
            size_t a = ROFF(bank, src);
            for (unsigned w = 0; w < n / 2; w++) {
                unsigned d = (unsigned)(v - 0x6200) + w;
                if (v < 0x6200 || d >= 0x400 || a + w * 2 + 1 >= size) break;
                s_fx_vram[c][d] = (uint16_t)(rom[a + w * 2] | rom[a + w * 2 + 1] << 8);
            }
            if (!e[7]) break;
        }
    }
    s_fx_ok = 1;
#undef ROFF
}

/* ---- P2's costume effects, drawn natively ------------------------------
 * The sprite build draws slots 1-30 through $01:926E: $01:927A JSR $9289
 * with D = the object and X = the sprite buffer index, $01:927D after it
 * (X past the object's sprites); $01:925C ends the build (high table done).
 * Sprites of a P2-owned object that use the effect tiles ($20-$5F, name
 * table 0) with the effect palette 1, while P1's costume is loaded and hers
 * differs, are hidden and drawn as PPU extra objects from her costume's
 * tiles and palette (captured from the ROM), in the same OAM slot. */

typedef struct { uint16_t x0, x1; uint8_t costume; } FxSeg;
/* [0] P1's view (the stock build), [1] P2's view in split screen (the build
 * coop_view2.c runs again from her camera: its own buffer, so its own
 * segments and objects; without them her shots showed P1's costume tiles) */
static FxSeg s_fx_seg[2][FX_SEGS];
static int s_fx_nseg[2], s_fx_shown;
static uint16_t s_fx_d, s_fx_x;
static PpuExtraObject s_fx_obj[FX_MAX];
static uint16_t s_fx_px[FX_MAX][32 * 32];
/* P2's view: double-buffered like its sprite copy (coop_view2.c s_spr2) */
static PpuExtraObject s_fx2_obj[2][FX_MAX];
static uint16_t s_fx2_px[2][FX_MAX][32 * 32];
static int s_fx2_n[2];

int s_build2;                   /* 1 while the sprite build runs again for P2's view */
void on_build_start(CpuState *c, uint32_t pc) { (void)c; (void)pc; vblk_build_start(s_build2 != 0); s_fx_nseg[s_build2 != 0] = 0; }
/* Sprites [x0, x1) of the buffer belong to P2: redraw them with her costume. */
static void fx_add_seg(uint16_t x0, uint16_t x1)
{
    int v = s_build2 != 0;
    int mine = g_ram[CO_PSTATE + 4] & 3, p1 = g_ram[PSTATE + 4] & 3;
    if (!mine || mine == p1 || s_fx_nseg[v] >= FX_SEGS) return;
    s_fx_seg[v][s_fx_nseg[v]].x0 = x0;
    s_fx_seg[v][s_fx_nseg[v]].x1 = x1;
    s_fx_seg[v][s_fx_nseg[v]].costume = (uint8_t)mine;
    s_fx_nseg[v]++;
}
void on_obj_draw(CpuState *c, uint32_t pc) { (void)pc; s_fx_d = c->D; s_fx_x = c->X; }
void on_obj_drawn(CpuState *c, uint32_t pc)
{
    (void)pc;
    vblk_obj_drawn(s_build2 != 0, s_fx_d, s_fx_x, (uint16_t)c->X);
    if (!s_coop_on || !s_fx_ok || !g_ram[CO_ACTIVE]) return;
    uint16_t d = s_fx_d;
    if (d < 0x04E0 || d >= 0x0E90 || (d - 0x0490) % 0x50 || c->X <= s_fx_x) return;
    if (!owner_p2((d - 0x0490) / 0x50)) return;
    if (g_ram[d + 6] == 0x5E) return;          /* the transformation tent: its own tiles */
    fx_add_seg(s_fx_x, (uint16_t)c->X);
}

void swap_hook(void) { swap_bytes(0x0E40, CO_HOOK2, REC_LEN); }
static int s_hook2_draw;
static uint16_t s_hook2_x0;
void on_hook_drawn(CpuState *c, uint32_t pc)
{
    (void)c; (void)pc;
    if (!s_coop_on) return;
    if (s_hook2_draw) {                    /* her hook is drawn: swap back */
        swap_hook();
        s_hook2_draw = 0;
        uint16_t x1 = rd16(0x0408);
        if (s_fx_ok && x1 > s_hook2_x0) fx_add_seg(s_hook2_x0, x1);
        return;
    }
    if (!g_ram[CO_ACTIVE] || !g_ram[CO_HOOK2] || !(g_ram[CO_HOOK2 + 8] & 0x08)) return;
    s_hook2_x0 = rd16(0x0408);
    swap_hook();
    s_hook2_draw = 1;
    interp_bridge_pre_opcode_redirect(0x019222);
}

static uint16_t fx_word(int c, unsigned a)
{
    a &= 0x7FFF;
    if (a >= 0x6200 && a < 0x6600) return s_fx_vram[c][a - 0x6200];
    return g_ppu ? g_ppu->vram[a] : 0;
}

/* Redraw the P2 segments of the sprite buffer into obj/pxs; hides the
 * game's sprites. Returns the count. */
static int fx_render(const FxSeg *seg, int nseg, PpuExtraObject *obj, uint16_t (*pxs)[32 * 32])
{
    static const uint8_t sizes[8][2] = { {8,16},{8,32},{8,64},{16,32},{16,64},{32,64},{16,32},{16,32} };
    int n = 0;
    unsigned base = (unsigned)(g_ppu->obsel & 7) << 13;
    for (int k = 0; k < nseg; k++) {
        int c = seg[k].costume;
        for (unsigned x = seg[k].x0; x < seg[k].x1 && x < 0x200 && n < FX_MAX; x += 4) {
            uint8_t *o = g_ram + OAM_BUF + x;
            unsigned i = x >> 2, tile = o[2], attr = o[3];
            if (o[1] >= 224 || (attr & 1) || ((attr >> 1) & 7) != 1 || tile < 0x20 || tile >= 0x60) continue;
            uint8_t hi = (uint8_t)(g_ram[0xFC80 + (i >> 2)] >> ((i & 3) * 2));
            int sz = sizes[g_ppu->obsel >> 5][(hi >> 1) & 1];
            int sx = o[0] | ((hi & 1) << 8);
            if (sx >= 256) sx -= 512;
            int hf = attr & 0x40, vf = attr & 0x80;
            uint16_t *px = pxs[n];
            for (int y = 0; y < sz; y++)
                for (int xx = 0; xx < sz; xx++) {
                    int u = hf ? sz - 1 - xx : xx, v = vf ? sz - 1 - y : y;
                    unsigned t = ((tile & 0xF0) + ((v >> 3) << 4)) & 0xF0;
                    t |= (tile + (u >> 3)) & 0x0F;
                    unsigned a = base + t * 16 + (v & 7);
                    uint16_t w0 = fx_word(c, a), w1 = fx_word(c, a + 8);
                    int b = 7 - (u & 7);
                    int ci = ((w0 >> b) & 1) | ((w0 >> (b + 8)) & 1) << 1 | ((w1 >> b) & 1) << 2 | ((w1 >> (b + 8)) & 1) << 3;
                    px[y * sz + xx] = ci ? (uint16_t)(0x8000 | (s_fx_pal[c][ci] & 0x7FFF)) : 0;
                }
            PpuExtraObject *e = &obj[n++];
            memset(e, 0, sizeof *e);
            e->x = sx; e->y = o[1];
            e->width = e->height = e->stride = (uint16_t)sz;
            e->priority = (uint8_t)((attr >> 4) & 3);
            e->oamSlot = (uint8_t)(i & 0x7F); e->order = 1;
            e->pixels = px;
            o[1] = 0xE0;                       /* hide the game's sprite */
        }
    }
    return n;
}

void on_build_end(CpuState *cpu, uint32_t pc)
{
    (void)cpu; (void)pc;
    vblk_build_end(s_build2 != 0);
    if (s_build2) {
        int k = MickeyCoopV2NextBuf();       /* the copy on_build_done is about to fill */
        s_fx2_n[k] = g_ppu ? fx_render(s_fx_seg[1], s_fx_nseg[1], s_fx2_obj[k], s_fx2_px[k]) : 0;
        s_fx_nseg[1] = 0;
        return;
    }
    int n = g_ppu ? fx_render(s_fx_seg[0], s_fx_nseg[0], s_fx_obj, s_fx_px) : 0;
    s_fx_nseg[0] = 0;
    if (n || s_fx_shown) MickeyCoopFxObjects(n ? s_fx_obj : NULL, (size_t)n);
    s_fx_shown = n;
}

int MickeyCoopFxIsView1(const PpuExtraObject *o)
{
    return o->pixels >= s_fx_px[0] && o->pixels < s_fx_px[0] + FX_MAX * 32 * 32;
}
size_t MickeyCoopFxView2(int k, const PpuExtraObject **o) { *o = s_fx2_obj[k & 1]; return (size_t)s_fx2_n[k & 1]; }

/* Drop the player-tile uploads ($6000-$61FF, P1's) queued since count c0
 * while P2's context was in. 0 = the queue looks broken. */
int gfxq_drop_player(unsigned c0)
{
    unsigned c1 = g_ram[GFXQ], k = c0;
    if (c0 > 16 || c1 > 16 || c1 < c0) return 0;
    for (unsigned i = c0; i < c1; i++) {
        uint16_t dst = rd16(GFXQ + 1 + i * 8);
        if (dst >= 0x6000 && dst < 0x6200) continue;
        if (k != i) memmove(g_ram + GFXQ + 1 + k * 8, g_ram + GFXQ + 1 + i * 8, 8);
        k++;
    }
    g_ram[GFXQ] = (uint8_t)k;
    return 1;
}
uint8_t s_eswap_q;              /* queue count when P2's context went in for an object */

int ev_player(void) { return g_ram[CO_EV] ? g_ram[CO_EV] - 1 : -1; }

static void ev_release(void)
{
    if (!g_ram[CO_HELD]) return;
    /* the held one is the partner of the event's player; his record is in
     * slot 0 when this runs (his pass) or in CO_REC / REC otherwise */
    int p = 1 - (g_ram[CO_HELD + 7] & 1);
    uint32_t r = rec_of(p);
    if (g_ram[r + 5] == 0x06 && rd16(r + 3) >= 0xE1A4 && rd16(r + 3) <= 0xE1AD) {
        memcpy(g_ram + r + 2, g_ram + CO_HELD + 1, 4);
    }
    g_ram[CO_HELD] = 0;
    fprintf(stderr, "coop: P%d released\n", p + 1);
}

/* The held one (in slot 0) follows the event's player (record tr). */
static void ev_mimic(uint32_t tr)
{
    wr16(REC + 0x0C, (uint16_t)(rd16(tr + 0x0C) + rd16(CO_HELD + 8)));
    wr16(REC + 0x0F, rd16(tr + 0x0F));
    g_ram[REC + 0x0B] = g_ram[tr + 0x0B];
    g_ram[REC + 0x0E] = g_ram[tr + 0x0E];
    g_ram[REC + 0x15] = (uint8_t)((g_ram[REC + 0x15] & ~1) | (g_ram[tr + 0x15] & 1));
    for (int i = 0x19; i <= 0x20; i++) g_ram[REC + i] = 0;
    g_ram[REC + 0x26] = 0x7F;               /* anim timer ($01:90A1 DEC +$26): no idle blink between copies */
    uint8_t st = g_ram[tr + 0x2D];
    uint16_t base = rd16(REC + 0x31);
    int body = st == 0x00 || st == 0x04 || st == 0x0C || st == 0x0E || st == 0x10;
    /* the first talking pose ends the copying for the rest of the event: the
     * script switches poses between lines, and copying in between made her
     * flicker between his frames and idle */
    if (!body) g_ram[CO_HELD + 6] = 1;
    if (body && !g_ram[CO_HELD + 6] && rd16(tr + 0x31) == base) {
        g_ram[REC + 0x2D] = st;
        g_ram[REC + 0x27] = g_ram[tr + 0x27];
        wr16(REC + 0x22, rd16(tr + 0x22));
    } else {                                /* talking poses: his idle frame */
        g_ram[REC + 0x2D] = 0;
        g_ram[REC + 0x27] = 0;
        wr16(REC + 0x22, (uint16_t)(0x2000 + base + rd16((uint16_t)(0x2000 + base))));
    }
}

/* Each player's pass (slot 0, before his coroutine runs). */
void ev_pass(void)
{
    if (!g_ram[CO_EV]) return;
    int p = cur_player(), t = ev_player();
    if (!g_ram[CO_ACTIVE]) return;
    if (p == t) {                           /* either player's Start skips it */
        uint16_t st = rd16(p ? 0x02CC : 0x02CE) & 0x1000;
        wr16(0x02D2, (uint16_t)(rd16(0x02D2) | st));
        return;
    }
    if (g_ram[CO_HELD]) { ev_mimic(rec_of(t)); return; }
    if (!alive(p) || pl(p)[PL_PARKED]) return;
    uint32_t tr = rec_of(t);
    memcpy(g_ram + CO_HELD + 1, g_ram + REC + 2, 4);
    g_ram[CO_HELD + 5] = g_ram[REC + 8];
    g_ram[CO_HELD + 7] = (uint8_t)t;
    g_ram[CO_HELD + 6] = 0;                 /* no talking pose seen yet */
    int left = g_ram[tr + 0x15] & 1;
    int x = rd16(tr + 0x0C) + (left ? 0x18 : -0x18);
    if (x < 0) x = 0;
    wr16(REC + 0x0C, (uint16_t)x);
    g_ram[REC + 0x0B] = 0;
    wr16(REC + 0x0F, rd16(tr + 0x0F));
    g_ram[REC + 0x0E] = 0;
    g_ram[REC + 0x15] = (uint8_t)((g_ram[REC + 0x15] & ~1) | left);
    wr16(CO_HELD + 8, (uint16_t)(x - rd16(tr + 0x0C)));
    ev_mimic(tr);
    g_ram[REC + 0x08] |= 0x08;              /* shown (bit 4, untouchable, makes him blink) */
    wr16(REC + 0x03, (uint16_t)HOLD_PC);
    g_ram[REC + 0x05] = (uint8_t)(HOLD_PC >> 16);
    g_ram[CO_HELD] = 1;                     /* the loop resumes him in the stub */
    fprintf(stderr, "coop: event by P%d, P%d held at x=%04X\n", t + 1, p + 1, x);
}

/* Once a frame, before the passes: is the event over? */
void ev_frame(void)
{
    if (!g_ram[CO_EV] && !g_ram[CO_HELD]) return;
    if (g_ram[0x0383] && g_ram[REC] && g_ram[CO_ACTIVE]) return;
    fprintf(stderr, "coop: event over\n");
    ev_release();
    g_ram[CO_EV] = 0;
}
