/* Co-op mod, virtual sprite VRAM blocks for the split screen.
 * Shared declarations: coop_internal.h.
 *
 * The game splits the enemy sprite area into 4 blocks of 64 tiles (tiles
 * $100-$1FF, palettes 4-7), one per enemy type on screen: use counts at
 * $194F+X, owner types at $1953+X, allocated by $02:F48E (one block $F5EF,
 * two $F631, four $F655), per type: $7FF700 = tile/attr base word (bit 15 =
 * allocated), $7FFB00 = block + 1, also kept in the object's +$3F. With the
 * split screen two parts of a level are live at once and 4 blocks do not
 * cover both views. When none is free, a type gets a virtual block (5-8)
 * instead:
 *   - its base word is block 1's ($8900: tile $100, palette 4);
 *   - every use of +$3F as an index into $194E (reuse $02:F505, child
 *     $01:A44E, release $03:92ED) is taken over for 5-8;
 *   - tile uploads aimed at it ($02:F52F the first, $01:943C streamed
 *     frames, and $01:9484 which adds to $01:943C's) get a VRAM address
 *     with bit 15 set ($8000 + block * $1000 + offset); when the frame is
 *     handed to the NMI ($01:8547 INC $040E, the NMI itself runs native)
 *     those are moved into a VRAM of ours and out of the queue;
 *   - its palette ($02:F598) goes to a palette of ours;
 *   - its objects' sprites (cut by object in the sprite build, as P2's
 *     costume effects are) are hidden in the OAM and drawn as PPU extra
 *     objects from our VRAM and palette. The sprites of P2's view's build
 *     are drawn the same way into that view (MickeyCoopVblkView2). */
#include "coop_internal.h"

#define VB_N      4                  /* virtual blocks, +$3F = 5..8 */
#define VB_FIRST  5
#define VB_BASE   0x8900u            /* block 1's base word: tile $100, palette 4, allocated */
#define VB_MAX    96                 /* extra objects per view */
#define VB_SEGS   48

static int s_vb_on;
static uint8_t s_vb_cnt[VB_N], s_vb_type[VB_N];
static uint16_t s_vb_vram[VB_N][0x1000];   /* tiles $100-$1FF */
static uint16_t s_vb_pal[VB_N][16];
static uint8_t s_vb_palok[VB_N];
static int s_vb_palv = -1;                 /* the block $02:F598 is loading the palette of */

static int vb_of_type(unsigned type)
{
    if (!(g_ram[0x1F701 + type * 2] & 0x80)) return -1;
    unsigned b = g_ram[0x1FB00 + type];
    if (b < VB_FIRST || b >= VB_FIRST + VB_N || !s_vb_cnt[b - VB_FIRST] || s_vb_type[b - VB_FIRST] != type) return -1;
    return (int)(b - VB_FIRST);
}
static int vb_of_obj(uint16_t d)
{
    unsigned b = g_ram[(uint16_t)(d + 0x3F)];
    return b >= VB_FIRST && b < VB_FIRST + VB_N && s_vb_cnt[b - VB_FIRST] ? (int)(b - VB_FIRST) : -1;
}

static void vb_reset(void)
{
    memset(s_vb_cnt, 0, sizeof s_vb_cnt);
    memset(s_vb_palok, 0, sizeof s_vb_palok);
    s_vb_palv = -1;
}

/* ---- allocation ---------------------------------------------------------- */

/* $02:F5FA / $F64E / $F66F: no free block (m=1 x=0). Take a virtual one:
 * the same as $F5FC-$F626 with block 5-8, then $F627 (CLC : RTS) with
 * X = type * 2 as $F61E leaves it. */
static void on_alloc_fail(CpuState *c, uint32_t pc)
{
    (void)pc;
    if (!s_vb_on) return;
    int v = 0;
    while (v < VB_N && s_vb_cnt[v]) v++;
    if (v == VB_N) return;                 /* those are full too: the stock failure */
    unsigned type = g_ram[0x002A];
    uint16_t obj = rd16(0x002E);
    s_vb_cnt[v] = 1;
    s_vb_type[v] = (uint8_t)type;
    s_vb_palok[v] = 0;
    memset(s_vb_vram[v], 0, sizeof s_vb_vram[v]);
    g_ram[(uint16_t)(obj + 0x3F)] = (uint8_t)(VB_FIRST + v);
    g_ram[0x1FB00 + type] = (uint8_t)(VB_FIRST + v);
    wr16((uint16_t)(obj + 0x2B), VB_BASE);
    g_ram[0x1F700 + type * 2] = (uint8_t)VB_BASE;
    g_ram[0x1F701 + type * 2] = (uint8_t)(VB_BASE >> 8);
    c->X = (uint16_t)(type * 2);
    if (getenv("MQ_VBLK_DBG")) fprintf(stderr, "vblk: type %02X -> virtual block %d (obj %04X)\n", type, VB_FIRST + v, obj);
    redirect(0x02F627);
}

/* $02:F505 INC $194E,X (a type already allocated, X = its block + 1). */
static void on_alloc_reuse(CpuState *c, uint32_t pc)
{
    (void)pc;
    unsigned b = c->X & 0xFF;
    if (b < VB_FIRST || b >= VB_FIRST + VB_N) return;
    if (s_vb_cnt[b - VB_FIRST] < 0xFF) s_vb_cnt[b - VB_FIRST]++;
    redirect(0x02F508);
}

/* $01:A44E: a child takes its parent's block (Y = +$3F). */
static void on_alloc_child(CpuState *c, uint32_t pc)
{
    (void)pc;
    unsigned b = c->Y & 0xFF;
    if (b < VB_FIRST || b >= VB_FIRST + VB_N) return;
    if (s_vb_cnt[b - VB_FIRST] < 0xFF) s_vb_cnt[b - VB_FIRST]++;
    redirect(0x01A455);
}

/* $03:92ED LDX $3F (an object dies): the last one frees the type's base
 * word, as $03:9301; $03:931C = STZ $3F : RTS. */
static void on_release(CpuState *c, uint32_t pc)
{
    (void)pc;
    unsigned b = g_ram[(uint16_t)(c->D + 0x3F)];
    if (b < VB_FIRST || b >= VB_FIRST + VB_N) return;
    int v = (int)(b - VB_FIRST);
    if (s_vb_cnt[v] && !--s_vb_cnt[v]) {
        unsigned type = s_vb_type[v];
        if (g_ram[0x1FB00 + type] == b) {
            g_ram[0x1F700 + type * 2] = 0;
            g_ram[0x1F701 + type * 2] = 0;
        }
        if (getenv("MQ_VBLK_DBG")) fprintf(stderr, "vblk: virtual block %u freed (type %02X)\n", b, type);
    }
    redirect(0x03931C);
}

/* $01:A54E: the blocks are reset (level start). */
static void on_blocks_reset(CpuState *c, uint32_t pc) { (void)c; (void)pc; vb_reset(); }

/* ---- uploads ---------------------------------------------------------------- */

static uint16_t vb_code(int v, uint16_t dst) { return (uint16_t)(0x8000u | (unsigned)v << 12 | ((dst - 0x7000u) & 0x0FFFu)); }

/* $02:F52F STA $0410,Y: the type's first upload (X = type * 2). */
static void on_upload_first(CpuState *c, uint32_t pc)
{
    (void)pc;
    int v = vb_of_type((c->X & 0x1FF) >> 1);
    if (v >= 0) c->A = vb_code(v, c->A);
}

/* $01:943C STA $0410,X: an object's streamed frame (D = the object). */
static void on_upload_frame(CpuState *c, uint32_t pc)
{
    (void)pc;
    int v = vb_of_obj(c->D);
    if (v >= 0 && c->A >= 0x7000 && c->A < 0x8000) c->A = vb_code(v, c->A);
}

static uint8_t bus8(uint8_t bank, uint16_t a)
{
    if (bank == 0x7E || bank == 0x7F) return g_ram[(uint32_t)(bank & 1) << 16 | a];
    if (a < 0x2000 && ((bank & 0x7F) < 0x40)) return g_ram[a];
    if (a >= 0x8000) {
        size_t o = (size_t)(bank & 0x7F) * 0x8000 + (a - 0x8000);
        return g_rom && o < s_v2_romsz ? g_rom[o] : 0;
    }
    return 0;
}

static void vb_publish(void);

/* $01:8547 INC $040E, the frame handed to the NMI (queue at $040F,
 * {dst, src, bank, size, vmain} each, $00:83C9): entries with bit 15 of
 * the VRAM address are ours. Copied into our VRAM, the rest moved down. */
static void on_queue(CpuState *c, uint32_t pc)
{
    (void)c; (void)pc;
    if (!s_vb_on) return;
    {
        unsigned n = g_ram[GFXQ], k = 0;
        if (n > 16) n = 16;
        for (unsigned i = 0; i < n; i++) {
            uint8_t *e = g_ram + 0x0410 + i * 8;
            uint16_t dst = (uint16_t)(e[0] | e[1] << 8);
            if (!(dst & 0x8000)) {
                if (k != i) memmove(g_ram + 0x0410 + k * 8, e, 8);
                k++;
                continue;
            }
            int v = (dst >> 12) & 3;
            unsigned w = dst & 0x0FFF;
            uint16_t src = (uint16_t)(e[2] | e[3] << 8);
            unsigned size = (unsigned)(e[5] | e[6] << 8);
            if (!size) size = 0x10000;
            for (unsigned b = 0; b < size && w < 0x1000; b += 2, w++)
                s_vb_vram[v][w] = (uint16_t)(bus8(e[4], (uint16_t)(src + b)) | bus8(e[4], (uint16_t)(src + b + 1)) << 8);
        }
        g_ram[GFXQ] = (uint8_t)k;
    }
    vb_publish();
}

/* $02:F5B1 (X = type * 2) and $02:F5C6 (Y = source in bank $0D, after
 * PHB : PLB): the palette of a virtual type is ours; $02:F5D8 = SEP #$30,
 * INC $03FA, PLB, RTS. */
static void on_pal_type(CpuState *c, uint32_t pc) { (void)pc; s_vb_palv = vb_of_type((c->X & 0x1FF) >> 1); }
static void on_pal_copy(CpuState *c, uint32_t pc)
{
    (void)pc;
    int v = s_vb_palv;
    s_vb_palv = -1;
    if (v < 0) return;
    for (int i = 0; i < 16; i++)
        s_vb_pal[v][i] = (uint16_t)(bus8(0x0D, (uint16_t)(0xF500 + c->Y + i * 2)) | bus8(0x0D, (uint16_t)(0xF501 + c->Y + i * 2)) << 8);
    s_vb_palok[v] = 1;
    redirect(0x02F5D8);
}

/* ---- sprites ---------------------------------------------------------------- */

typedef struct { uint16_t x0, x1; uint8_t v; } VbSeg;
typedef struct { int16_t x, y; uint16_t tile; uint8_t attr, big, v, slot; } VbSpr;
static VbSeg s_seg[2][VB_SEGS];
static int s_nseg[2];
static VbSpr s_spr[2][VB_MAX];
static int s_nspr[2], s_pend[2];

/* [buffer][view]: the NMI after the build shows its OAM, the host draws
 * the frame before that one's: drawn objects are published a frame later */
static PpuExtraObject s_obj[2][2][VB_MAX];
static uint16_t s_px[2][2][VB_MAX][64 * 64];
static int s_nobj[2][2], s_buf;

void vblk_build_start(int view) { s_nseg[view] = 0; }

void vblk_obj_drawn(int view, uint16_t d, uint16_t x0, uint16_t x1)
{
    if (!s_vb_on || x1 <= x0 || s_nseg[view] >= VB_SEGS) return;
    if (d < 0x04E0 || d >= 0x0E90 || (d - 0x0490) % 0x50) return;
    int v = vb_of_obj(d);
    if (v < 0) return;
    VbSeg *s = &s_seg[view][s_nseg[view]++];
    s->x0 = x0; s->x1 = x1; s->v = (uint8_t)v;
}

/* $01:925C, the build's end: the sprites of virtual objects are taken out
 * of the OAM buffer (drawn at the NMI, with that frame's uploads). */
void vblk_build_end(int view)
{
    s_nspr[view] = 0;
    s_pend[view] = 1;
    for (int k = 0; k < s_nseg[view]; k++) {
        VbSeg *s = &s_seg[view][k];
        for (unsigned x = s->x0; x < s->x1 && x < 0x200 && s_nspr[view] < VB_MAX; x += 4) {
            uint8_t *o = g_ram + OAM_BUF + x;
            unsigned i = x >> 2, tile = o[2] | (o[3] & 1) << 8;
            if (o[1] >= 0xE0 && o[1] < 0xF0) continue;         /* hidden */
            if (tile < 0x100) continue;                          /* not the block's tiles */
            uint8_t hi = (uint8_t)(g_ram[0xFC80 + (i >> 2)] >> ((i & 3) * 2));
            VbSpr *p = &s_spr[view][s_nspr[view]++];
            int sx = o[0] | ((hi & 1) << 8);
            p->x = (int16_t)(sx >= 256 ? sx - 512 : sx);
            p->y = (int16_t)(o[1] >= 0xF0 ? o[1] - 256 : o[1]);
            p->tile = (uint16_t)tile; p->attr = o[3]; p->big = (hi >> 1) & 1;
            p->v = s->v; p->slot = (uint8_t)(i & 0x7F);
            o[1] = 0xE0;
        }
    }
    s_nseg[view] = 0;
}

static void vb_raster(int bi, int view)
{
    static const uint8_t sizes[8][2] = { {8,16},{8,32},{8,64},{16,32},{16,64},{32,64},{16,32},{16,32} };
    int n = 0;
    for (int k = 0; k < s_nspr[view] && n < VB_MAX; k++) {
        const VbSpr *p = &s_spr[view][k];
        int sz = sizes[(g_ppu->obsel >> 5) & 7][p->big];
        int hf = p->attr & 0x40, vf = p->attr & 0x80, pal = (p->attr >> 1) & 7;
        const uint16_t *vp = pal == 4 && s_vb_palok[p->v] ? s_vb_pal[p->v] : NULL;
        uint16_t *px = s_px[bi][view][n];
        for (int y = 0; y < sz; y++)
            for (int xx = 0; xx < sz; xx++) {
                int u = hf ? sz - 1 - xx : xx, w = vf ? sz - 1 - y : y;
                unsigned t = ((p->tile & 0x1F0) + ((w >> 3) << 4)) & 0x1F0;
                t |= (p->tile + (u >> 3)) & 0x0F;
                unsigned a = ((t - 0x100) & 0xFF) * 16 + (w & 7);
                uint16_t w0 = s_vb_vram[p->v][a], w1 = s_vb_vram[p->v][a + 8];
                int b = 7 - (u & 7);
                int ci = ((w0 >> b) & 1) | ((w0 >> (b + 8)) & 1) << 1 | ((w1 >> b) & 1) << 2 | ((w1 >> (b + 8)) & 1) << 3;
                uint16_t col = vp ? vp[ci] : g_ppu->cgram[0x80 + pal * 16 + ci];
                px[y * sz + xx] = ci ? (uint16_t)(0x8000 | (col & 0x7FFF)) : 0;
            }
        PpuExtraObject *e = &s_obj[bi][view][n++];
        memset(e, 0, sizeof *e);
        e->x = p->x; e->y = p->y;
        e->width = e->height = e->stride = (uint16_t)sz;
        e->priority = (uint8_t)((p->attr >> 4) & 3);
        e->oamSlot = p->slot; e->order = 1;
        e->pixels = px;
    }
    s_nobj[bi][view] = n;
}

static void vb_publish(void)
{
    if (!g_ppu) return;
    int pub = s_buf;
    MickeyCoopVblkObjects(s_nobj[pub][0] ? s_obj[pub][0] : NULL, (size_t)s_nobj[pub][0]);
    for (int view = 0; view < 2; view++) {
        s_nobj[pub ^ 1][view] = 0;
        if (!s_pend[view]) continue;
        s_pend[view] = 0;
        vb_raster(pub ^ 1, view);
        if (getenv("MQ_VBLK_DBG") && s_nobj[pub ^ 1][view] && !(snes_frame_counter % 30)) {
            const VbSpr *p = &s_spr[view][0];
            int nz = 0;
            for (int i = 0; i < 0x1000; i++) nz += s_vb_vram[p->v][i] != 0;
            fprintf(stderr, "vblk: view %d: %d sprites (first at %d,%d tile %03X, block %d has %d words, pal %d)\n", view + 1,
                    s_nobj[pub ^ 1][view], p->x, p->y, p->tile, VB_FIRST + p->v, nz, s_vb_palok[p->v]);
        }
    }
    s_buf = pub ^ 1;
}

int MickeyCoopVblkIsView1(const PpuExtraObject *o)
{
    for (int b = 0; b < 2; b++)
        if (o->pixels >= s_px[b][0][0] && o->pixels < s_px[b][0][0] + VB_MAX * 64 * 64) return 1;
    return 0;
}
size_t MickeyCoopVblkView2(const PpuExtraObject **o) { *o = s_obj[s_buf ^ 1][1]; return (size_t)s_nobj[s_buf ^ 1][1]; }

/* A state load: the virtual blocks are rebuilt from the objects (+$3F) and
 * their tiles and palette reloaded as $02:F514 / $02:F598 do. */
void vblk_state_loaded(void)
{
    if (!s_vb_on) return;
    vb_reset();
    for (int i = 1; i < 32; i++) {
        uint16_t d = (uint16_t)(0x0490 + i * 0x50);
        unsigned b = g_ram[d + 0x3F];
        if (!g_ram[d] || b < VB_FIRST || b >= VB_FIRST + VB_N) continue;
        int v = (int)(b - VB_FIRST);
        if (!s_vb_cnt[v]) { s_vb_type[v] = g_ram[d + 6]; memset(s_vb_vram[v], 0, sizeof s_vb_vram[v]); }
        s_vb_cnt[v]++;
        g_ram[d + 0x28] = (uint8_t)~g_ram[d + 0x27];      /* streamed frames: upload again */
    }
    for (int v = 0; v < VB_N; v++) {
        if (!s_vb_cnt[v]) continue;
        unsigned type = s_vb_type[v], x = type * 2;
        uint16_t src = (uint16_t)(g_ram[0x1F500 + x] | g_ram[0x1F501 + x] << 8);
        uint16_t ti = (uint16_t)(bus8(0x02, (uint16_t)(0xF6F9 + x)) | bus8(0x02, (uint16_t)(0xF6FA + x)) << 8);
        unsigned size = (unsigned)(bus8(0x02, (uint16_t)(0xF739 + ti)) | bus8(0x02, (uint16_t)(0xF73A + ti)) << 8);
        if (bus8(0x02, (uint16_t)(0xF679 + type)) == 2)   /* uploaded at allocation */
            for (unsigned k = 0; k + 1 < size && k / 2 < 0x1000; k += 2)
                s_vb_vram[v][k / 2] = (uint16_t)(g_ram[0x10000 + (uint16_t)(src + k)] | g_ram[0x10000 + (uint16_t)(src + k + 1)] << 8);
        unsigned py = (unsigned)g_ram[0x1FA00 + type] * 32;
        for (int i = 0; i < 16; i++)
            s_vb_pal[v][i] = (uint16_t)(bus8(0x0D, (uint16_t)(0xF500 + py + i * 2)) | bus8(0x0D, (uint16_t)(0xF501 + py + i * 2)) << 8);
        s_vb_palok[v] = 1;
    }
}

/* Installed with the split screen. Each hook site is checked first. */
void vblk_install(const uint8_t *rom, size_t size)
{
    const char *e = getenv("MQ_COOP_VBLK");
    if (e && e[0] == '0') return;
    static const struct { uint8_t bank; uint16_t pc; uint8_t op[3]; void (*fn)(CpuState *, uint32_t); } k[] = {
        { 0x02, 0xF5FA, { 0x38, 0x60, 0xA9 }, on_alloc_fail },    /* SEC : RTS */
        { 0x02, 0xF64E, { 0x38, 0x60, 0xFE }, on_alloc_fail },
        { 0x02, 0xF66F, { 0x38, 0x60, 0xFE }, on_alloc_fail },
        { 0x02, 0xF505, { 0xFE, 0x4E, 0x19 }, on_alloc_reuse },   /* INC $194E,X */
        { 0x01, 0xA44E, { 0xB9, 0x4E, 0x19 }, on_alloc_child },   /* LDA $194E,Y */
        { 0x03, 0x92ED, { 0xA6, 0x3F, 0xF0 }, on_release },       /* LDX $3F */
        { 0x01, 0xA54E, { 0xA2, 0x03, 0x00 }, on_blocks_reset },  /* LDX #$0003 */
        { 0x02, 0xF52F, { 0x99, 0x10, 0x04 }, on_upload_first },  /* STA $0410,Y */
        { 0x01, 0x943C, { 0x9D, 0x10, 0x04 }, on_upload_frame },  /* STA $0410,X */
        { 0x01, 0x8547, { 0xEE, 0x0E, 0x04 }, on_queue },         /* INC $040E */
        { 0x02, 0xF5B1, { 0xBF, 0x00, 0xF7 }, on_pal_type },      /* LDA $7FF700,X */
        { 0x02, 0xF5C6, { 0xC2, 0x20, 0xB9 }, on_pal_copy },      /* REP #$20 */
    };
    for (size_t i = 0; i < sizeof k / sizeof k[0]; i++) {
        size_t o = (size_t)(k[i].bank & 0x7F) * 0x8000 + (k[i].pc - 0x8000);
        if (o + 3 > size || memcmp(rom + o, k[i].op, 3)) { fprintf(stderr, "coop: unexpected code at $%02X:%04X, no virtual blocks\n", k[i].bank, k[i].pc); return; }
    }
    for (size_t i = 0; i < sizeof k / sizeof k[0]; i++)
        if (!interp_bridge_add_pre_opcode_hook((uint32_t)k[i].bank << 16 | k[i].pc, k[i].fn))
            fprintf(stderr, "coop: vblk hook $%02X:%04X not armed\n", k[i].bank, k[i].pc);
    s_vb_on = 1;
    fprintf(stderr, "coop: virtual sprite blocks on\n");
}
