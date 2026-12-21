/* Co-op mod, split screen: second spawn camera, camera locks, split draw (split out of coop.c).
 * Shared declarations: coop_internal.h. */
#include "coop_internal.h"

int s_vlim = SPLIT_VLIM;            /* MQ_COOP_VLIM */
int s_split_view, s_split_a, s_split_b;   /* on, left/right player's screen x */

int MickeyCoopSplit(void) { return s_coop_on && s_split; }

/* Can player p be taken out of play right now without breaking anything? */
int balloon_safe(int p)
{
    if (!alive(p) || pl(p)[PL_PARKED] || g_ram[CO_EV] || g_ram[CO_HELD] || g_ram[0x0383]) return 0;
    if (g_ram[0x1D8D]) return 0;                                    /* boss arena */
    if (p == 0)
        return g_ram[0x02B1] && !g_ram[0x1957] && !g_ram[0x1961] && !g_ram[0x0E40] &&
               g_ram[COSTUME] == g_ram[COSTUME + 1];
    return g_ram[CO_PSTATE + 1] && !g_ram[CO_G2 + 0x17] && !g_ram[CO_G2 + 0x21] && !g_ram[CO_HOOK2] &&
           g_ram[CO_PSTATE + 3] == g_ram[CO_PSTATE + 4];
}

void distance_balloon(int p)
{
    uint32_t r = p ? CO_REC : REC;
    wr16(r + 0x03, (uint16_t)PARK_PC);
    g_ram[r + 0x05] = (uint8_t)(PARK_PC >> 16);
    g_ram[r + 0x08] = (uint8_t)((g_ram[r + 0x08] & ~0x08) | 0x10);   /* hidden, untouchable */
    for (int i = 0x19; i <= 0x20; i++) g_ram[r + i] = 0;
    if (p) g_ram[CO_G2 + 0x70] = 0; else g_ram[0x0344] = 0;        /* "being hit" */
    pl(p)[PL_PARKED] = 1;
    pl(p)[PL_PHASE] = PH_WAIT;
    wr16(CO_PL(p) + PL_TIMER, 1);                                  /* balloon on his next pass */
    g_ram[CO_SOFT] |= (uint8_t)(1u << p);
    fprintf(stderr, "coop: P%d too far, balloon\n", p + 1);
}

static int s_balloon_req, s_posswap_req;
void MickeyCoopRequestBalloon(int p) { s_balloon_req |= 1 << p; }
void MickeyCoopRequestPosSwap(void) { s_posswap_req = 1; }
void lr_balloon(void)
{
    int req = s_balloon_req, sw = s_posswap_req;
    s_balloon_req = s_posswap_req = 0;
    if (!s_coop_on || !g_ram[CO_ACTIVE] || !s_in_level) return;
    for (int p = 0; p < 2; p++) {
        int q = (p == 1 && g_mickey_mirror_input) ? 0 : p;
        uint16_t held = rd16(0x02C8 + q * 2), pressed = rd16(0x02CC + q * 2);
        int combo = (held & 0x2030) == 0x2030 && (pressed & 0x2030);
        if (!combo && !(req >> p & 1)) continue;
        if (!alive(1 - p) || !balloon_safe(p)) continue;
        distance_balloon(p);
        fprintf(stderr, "coop: P%d balloon on request\n", p + 1);
    }
    if (sw && alive(0) && alive(1) && !pl(0)[PL_PARKED] && !pl(1)[PL_PARKED] && !g_ram[CO_EV]) {
        swap_bytes(REC + 0x0B, CO_REC + 0x0B, 6);          /* x, y with their fractions */
        swap_bytes(REC + 0x15, CO_REC + 0x15, 1);          /* facing */
        for (int i = 0x19; i <= 0x20; i++) g_ram[REC + i] = g_ram[CO_REC + i] = 0;   /* no speed */
        fprintf(stderr, "coop: swapped places\n");
    }
}

int s_dist_balloon;                 /* MQ_COOP_DBALLOON=1: distance balloon on (off for now) */
int split_far(int lo, int hi)
{
    if (!s_dist_balloon) return 0;
    int x0 = rd16(REC + 0x0C), x1 = rd16(CO_REC + 0x0C);
    int y0 = rd16(REC + 0x0F), y1 = rd16(CO_REC + 0x0F);
    /* at the edge the wide screen clamp ($01:E500, on_screen_clamp) holds
     * them: camera + 16 - e .. camera + 240 + e */
    int e = MickeyWsExtra(), cam = rd16(0x1AF1);
    (void)lo; (void)hi;
    lo = cam + 20 - e; hi = cam + 236 + e;
    int out0 = x0 <= lo || x0 >= hi, out1 = x1 <= lo || x1 >= hi;
    int victim = -1;
    if (out0 != out1) victim = out0 ? 1 : 0;       /* the one still inside fell behind */
    else if (out0) victim = 1;
    else if (y0 - y1 > s_vlim || y1 - y0 > s_vlim) {
        /* the one who moved less this frame fell behind (the other one is
         * climbing or dropping ahead) */
        victim = rd16(CO_PREV + 8) < rd16(CO_PREV + 10) ? 0 : 1;
    }
    if (victim < 0 || g_ram[CO_GRACE] || !balloon_safe(victim)) return 0;
    distance_balloon(victim);
    return 1;
}

static int s_sp2_valid;
/* An entry P2's spawner could not spawn: no free sprite VRAM block ($194F-
 * $1952, 4 types at a time, taken by what P1's view shows) or no free slot.
 * The spawner never asks again, so it sweeps her view once more when a
 * block is free (save1: the ghosts $3A above her). */
static int s_sp2_retry, s_sp2_retry_at;
static uint8_t s_sp2_state[SPAWN_LEN], s_sp1_state[SPAWN_LEN];
static uint16_t s_sp1_cam[2];
static int s_sp2_cam[2];                   /* P2's spawner camera, walks to cam2_pos */

/* Still shown in his half of the split: alive, or dying but not yet fallen
 * off the screen (parked at the end of the fall, $01:DF65). */
int in_view(int p)
{
    if (p == 1 && !g_ram[CO_ACTIVE]) return 0;
    return pl(p)[PL_PHASE] <= PH_DYING && !pl(p)[PL_PARKED];
}

int cam2_on(void)
{
    return s_coop_on && s_split && s_in_level && g_ram[CO_ACTIVE] && in_view(1);
}

/* Rooms: a level is cut into rooms by 256-px pages missing from BG1's page
 * table ($7F:FC22, word per page, 16 a row, negative = missing; $01:C69B).
 * P1's camera never shows one: after the clamp to the level's ends
 * ($01:C565) it is pushed to the next page when its left (top) edge is on a
 * missing page, or back to its page's start when its right (bottom) edge is
 * ($01:C5FB / $01:C651). P2's camera does the same. */
static int page_missing(int x, int y)
{
    if (x < 0 || y < 0) return 1;
    uint32_t i = 0x1FC22u + (uint32_t)(((y >> 3) & 0x1E0) | ((x >> 7) & 0x1E));
    return (g_ram[i + 1] & 0x80) != 0;
}
int MickeyPageMissing(int x, int y) { return page_missing(x, y); }   /* widescreen.c */
static void cam_rooms_y(int x, int *py)
{
    int y = *py;
    /* The wide camera can straddle a page the 4:3 one never touches (stage
     * $08's shaft, one page wide: x $60 instead of 0). That is no reason to
     * move y (it skipped a screen at a time down the shaft): test the page
     * the 4:3 camera would be on. */
    int l = page_missing(x, y), r = page_missing(x + 255, y);
    if (r && !l) x &= ~0xFF;
    else if (l && !r) x = (x & ~0xFF) + 0x100;
    if (page_missing(x, y) || page_missing(x + 255, y)) {
        if (!page_missing(x, y + 256) || !page_missing(x + 255, y + 256)) y = (y & ~0xFF) + 0x100;
    } else if (page_missing(x, y + 255) || page_missing(x + 255, y + 255)) y &= ~0xFF;
    *py = y;
}
static void cam_rooms(int *px, int *py, int e)
{
    int x = *px, y = *py;
    /* horizontally the whole wide field: camera - e .. camera + 255 + e */
    int l = x - e, r = x + 255 + e;
    if (page_missing(l, y) || page_missing(l, y + 255)) {
        int n = (l & ~0xFF) + 0x100;
        if (!page_missing(n, y) || !page_missing(n, y + 255)) {
            x = n + e;
            if (page_missing(x + 255 + e, y)) x = n;       /* a room narrower than the field */
        }
    } else if (page_missing(r, y) || page_missing(r, y + 255)) {
        x = (r & ~0xFF) - 256 - e;
        /* one page wide (stage $08's shaft): the camera went to -96 and held
         * P1 off the screen. Stay on the page, as at 4:3. */
        if (page_missing(x - e, y)) x += e;
    }
    *px = x; *py = y;
    cam_rooms_y(x, py);
}

/* The same for the game's camera (P1's, or the one view): widescreen.c */
void MickeyCamRooms(int *cx, int *cy, int e)
{
    /* as $01:C5FB / $C651: x is tested at the y of the frame before ($1D67),
     * y at the x that leaves. With the new y a step of 6 px down in a
     * one-page-high room (stage $05's top) threw x a screen back. */
    int y0 = rd16(0x1D67);
    cam_rooms(cx, &y0, e);
    cam_rooms_y(*cx, cy);
}

void cam2_pos(int *cx, int *cy)
{
    /* rec_of: during an object's turn that sees P2 (or P2's own pass) her
     * record is the one in slot 0, and CO_REC holds P1's */
    uint32_t r = rec_of(1);
    int x = rd16(r + 0x0C) - 0x80, y = rd16(r + 0x0F) - 0x90;
    int xm = rd16(0x1D82), ym = rd16(0x1D84), e = MickeyWsExtra();
    /* the wide field shows camera - e .. camera + 256 + e: keep it inside */
    if (xm >= 2 * e) { if (x > xm - e) x = xm - e; if (x < e) x = e; }
    else x = xm / 2;
    if (y > ym) y = ym; if (y < 0) y = 0;
    /* no page above or below the one she is on: y gives way, not x */
    int px = rd16(r + 0x0C);
    if (page_missing(px, y)) { if (!page_missing(px, y + 255)) y = (y & ~0xFF) + 0x100; }
    else if (page_missing(px, y + 255)) y &= ~0xFF;
    cam_rooms(&x, &y, e);
    *cx = x; *cy = y;
}

/* $01:84FE, after the stock spawn: run it once more for P2's camera. */
void on_spawn_done(CpuState *c, uint32_t pc)
{
    (void)c; (void)pc;
    if (s_spawn2) {                        /* P2's pass done: P1's camera back */
        memcpy(s_sp2_state, g_ram + SPAWN_ST, SPAWN_LEN);
        memcpy(g_ram + SPAWN_ST, s_sp1_state, SPAWN_LEN);
        wr16(0x1AF1, s_sp1_cam[0]); wr16(0x1AF5, s_sp1_cam[1]);
        s_spawn2 = 0;
        fp_end(FP_SPAWN2, 1);
        return;
    }
    if (!cam2_on() || !s_split_view) { s_sp2_valid = 0; return; }   /* one view: P1's spawner sees her */
    static int last_frame = -1;            /* once a frame (the hook can fire again here) */
    if (last_frame == snes_frame_counter) return;
    last_frame = snes_frame_counter;
    memcpy(s_sp1_state, g_ram + SPAWN_ST, SPAWN_LEN);
    s_sp1_cam[0] = rd16(0x1AF1); s_sp1_cam[1] = rd16(0x1AF5);
    if (s_sp2_retry && s_sp2_valid && (int)snes_frame_counter - s_sp2_retry_at >= 30 &&
        (!g_ram[0x194F] || !g_ram[0x1950] || !g_ram[0x1951] || !g_ram[0x1952])) {
        s_sp2_retry = 0;
        s_sp2_valid = 0;                    /* sweep her view again */
    }
    /* The spawner ($02:F21D) only looks at a 32-px column when its window
     * edge steps onto it ($1F72 = camera in 32-px steps, $1F70/$1F6E = left
     * column / one past the right one, 18 columns), with the whole Y window
     * ($1AF5 - $40 .. + $140). So its camera must sweep, at most 32 px a
     * frame, or what lies inside P2's view never spawns. */
    int cx, cy;
    cam2_pos(&cx, &cy);
    /* First time (a restart: level, split view opening, state load): P1's
     * window, moved by whole columns so that it lies just beside P2's view,
     * at her height; it then sweeps across her view. Started from P1's
     * window as it was, the columns both windows share were never looked
     * at, and enemies in her view only appeared when P1's edge reached them
     * (save1: the ghosts $3A above her when Mickey walked right). */
    if (!s_sp2_valid) {
        memcpy(s_sp2_state, s_sp1_state, SPAWN_LEN); s_sp2_valid = 1;
        int f72 = (int16_t)(s_sp2_state[8] | s_sp2_state[9] << 8);
        int left = s_sp2_state[6], right = s_sp2_state[4];
        int w = (right - left) * 32;                  /* window width */
        int k = cx >= f72 ? (cx - w - 32 - f72) >> 5 : (cx + w + 32 - f72 + 31) >> 5;
        if (left + k < 0) k = (cx + w + 32 - f72 + 31) >> 5;   /* no room on the left */
        f72 += k * 32;
        s_sp2_state[8] = (uint8_t)f72; s_sp2_state[9] = (uint8_t)(f72 >> 8);
        s_sp2_state[6] = (uint8_t)(left + k); s_sp2_state[4] = (uint8_t)(right + k);
        s_sp2_state[10] = (uint8_t)cy; s_sp2_state[11] = (uint8_t)(cy >> 8);   /* $1F74: no Y step */
        s_sp2_cam[0] = f72; s_sp2_cam[1] = cy;
        if (getenv("MQ_SP2_DBG")) fprintf(stderr, "sp2 restart target %04X,%04X start %04X cols %02X-%02X (p1 %04X)\n", cx, cy, f72, left + k, right + k, s_sp1_cam[0]);
    }
    for (int i = 0; i < 2; i++) {
        int t = i ? cy : cx, d = t - s_sp2_cam[i];
        if (d > 32) d = 32; if (d < -32) d = -32;
        s_sp2_cam[i] += d;
    }
    cx = s_sp2_cam[0]; cy = s_sp2_cam[1];
    memcpy(g_ram + SPAWN_ST, s_sp2_state, SPAWN_LEN);
    wr16(0x1AF1, (uint16_t)cx); wr16(0x1AF5, (uint16_t)cy);
    s_spawn2 = 1;
    fp_begin(FP_SPAWN2);
    redirect(0x0184FA);
}

/* $03:927D (X only, pairs at $00:CD5A) and $03:928F (Y only, $00:CD6A):
 * same, the stock exits are $928C / $929E (SEP #$20 : RTS). */
void on_range_axis(CpuState *c, uint32_t pc)
{
    if (s_spawn2 || !s_sp2_valid || !cam2_on()) return;
    int cx, cy, yax = pc == 0x03928Fu;
    cam2_pos(&cx, &cy);
    uint32_t x = c->X & 0xFF, d = c->D;
    const uint8_t *t = g_rom + (yax ? 0x4D6A : 0x4D5A) + x;
    uint16_t a = (uint16_t)(t[0] | t[1] << 8), b = (uint16_t)(t[2] | t[3] << 8);
    uint16_t o = rd16(d + (yax ? 0x0F : 0x0C));
    if ((uint16_t)((yax ? cy : cx) + 0x80 - o + a) >= b) return;
    c->_flag_C = 0;
    redirect(yax ? 0x03929Eu : 0x03928Cu);
}

/* $01:E1B0, pit test: fallen when y > limit + $F8, the limit being the
 * level's lowest camera $1D84, or the camera $1AF5 when $1D8B is set.
 * $01:E1C4 = SEP #$20 : RTS, carry clear = fallen. In co-op the limit is
 * always the player's camera (P2's own in split): with the level's bottom
 * (1-2: $800) a player who fell out of a held camera (rooms, the partner)
 * kept falling unseen for seconds, then the balloon came back late. */
void on_pit_test(CpuState *c, uint32_t pc)
{
    (void)pc;
    if (!s_coop_on || !g_ram[CO_ACTIVE] || !s_in_level) return;
    if (g_ram[0x04A0] & 0x80) return;                  /* as $01:E1AB: y < 0, the stock RTS */
    int cy = rd16(0x1AF5);
    if (g_ram[CO_INP2] && cam2_on()) { int cx; cam2_pos(&cx, &cy); }
    c->_flag_C = (uint16_t)(cy + 0xF8) >= rd16(0x049F);
    redirect(0x01E1C4);
}

void dbg_kill(CpuState *c, uint32_t pc)
{
    uint16_t d = c->D, x = rd16(d + 0x0C), p2 = rd16(CO_REC + 0x0C);
    if (d < 0x04E0 || d >= 0x0E90 || (x > p2 ? x - p2 : p2 - x) > 0x100) return;
    uint16_t sp = c->S;
    fprintf(stderr, "kill@%06X type=%02X x=%04X y=%04X f08=%04X stk=%02X%02X %02X%02X\n", pc, g_ram[d + 6], x, rd16(d + 0x0F), rd16(d + 8),
            g_ram[sp + 2], g_ram[sp + 1], g_ram[sp + 4], g_ram[sp + 3]);
}

void dbg_alloc(CpuState *c, uint32_t pc)
{
    if (!s_spawn2) return;
    if (pc == 0x02F2ECu) { if ((c->X & 0xFF) >= 0x40) fprintf(stderr, "sp2 bucket %02X n=%d y22=%d win=%04X-%04X\n", c->X & 0xFF, g_ram[0xC500 + (c->X & 0xFF)], g_ram[0x22], rd16(0x1F6A), rd16(0x1F6C)); return; }
    if (pc == 0x02F311u) { fprintf(stderr, "sp2   entry idx=%02X flag=%02X\n", c->X & 0xFF, g_ram[0x1C700 - 0x10000 + 0xC700 - 0xC700 + 0xC700 + (c->X & 0xFF) - 0xC700 + 0xC700] ); return; }
    if (pc == 0x02F458u) fprintf(stderr, "sp2 alloc type=%02X free=%02X\n", c->A & 0xFF, g_ram[0x194A]);
    else fprintf(stderr, "sp2 alloc FAIL free=%02X\n", g_ram[0x194A]);
}

/* $02:F389 (A = type of map entry $20, about to be spawned): with two
 * spawners an entry could end up alive twice (save4: two of the same enemy),
 * and the full table then had no slot left for the leaf maker ($2D). Skip an
 * entry whose object is still alive; $02:F3CC goes on to the next entry. */
void on_spawn_entry(CpuState *c, uint32_t pc)
{
    (void)pc;
    uint8_t idx = g_ram[(uint16_t)(c->D + 0x20)], type = c->A & 0xFF;
    /* P2's spawner sweeping from P1's camera to hers (a restart: load, split
     * view opening) used to spawn everything on the way; those objects died
     * a frame later but held the 4 sprite VRAM blocks ($194F-$1952) just when
     * the leaf maker in her view asked for one, and the spawner never asks
     * again. Entries far from her view wait for a camera to reach them. */
    if (s_spawn2) {
        uint16_t y = c->Y;                            /* $1E: entry offset, table $DDF0 in bank DB */
        uint32_t o = (uint32_t)(c->DB & 0x7F) * 0x8000u + (0xDDF0u - 0x8000u) + y;
        int ex = g_rom[o + 2] | (g_rom[o + 3] & 0x3F) << 8, ey = g_rom[o + 4] | (g_rom[o + 5] & 0x3F) << 8;
        int cx, cy, e = MickeyWsExtra();
        cam2_pos(&cx, &cy);
        if (ex < cx - e - 0x80 || ex > cx + 256 + e + 0x80 || ey < cy - 0x80 || ey > cy + 224 + 0x80) {
            redirect(0x02F3CC);
            return;
        }
    }
    for (int i = 1; i < 32; i++) {
        const uint8_t *e = g_ram + 0x0490 + i * 0x50;
        if (e[0] && e[6] == type && e[0x34] == idx) {
            g_ram[0xC700 + idx] |= 1;
            redirect(0x02F3CC);
            return;
        }
    }
}

/* $02:F489: the allocator's "failed" exit. */
void on_spawn_fail(CpuState *c, uint32_t pc)
{
    if (getenv("MQ_SP2_DBG")) dbg_alloc(c, pc);
    if (!s_spawn2) return;
    s_sp2_retry = 1;
    s_sp2_retry_at = (int)snes_frame_counter;
}

/* $02:F1B0, a level's spawn set-up: P2's spawner starts over. */
void on_spawn_reset(CpuState *c, uint32_t pc) { (void)c; (void)pc; s_sp2_valid = 0; s_sp2_retry = 0; }
/* A state saved when the co-op block was at $7F:F800 (coop_internal.h
 * CO_BASE): moved to its place, and the game's type table entries it sat on
 * ($7F:F700 + type * 2, types $80-$FF) cleared, unallocated. A 2P state has
 * CO_ACTIVE = 1 there; the table only holds base words ($xx00/$40/$80/$C0). */
static void move_old_block(void)
{
    if (!s_coop_on || g_ram[CO_OLD_BASE] != 1) return;
    for (int i = 0; i < 0x100; i++) if (g_ram[CO_BASE + i]) return;
    memcpy(g_ram + CO_BASE, g_ram + CO_OLD_BASE, 0x100);
    memset(g_ram + CO_OLD_BASE, 0, 0x100);
    fprintf(stderr, "coop: state from an older build, co-op block moved from $7F:F800 to $7F:EE00\n");
}
void MickeyCoopOnStateLoaded(void) { move_old_block(); s_sp2_valid = 0; vblk_state_loaded(); }

/* $03:9213 (D = object, X = class pair offset): in range of P2's camera too.
 * Out of range = carry set; $03:9210 is the stock in-range exit. */
void on_range(CpuState *c, uint32_t pc)
{
    (void)pc;
    if (s_spawn2 || !s_sp2_valid || !cam2_on()) return;
    int cx, cy;
    cam2_pos(&cx, &cy);
    uint32_t x = c->X & 0xFF, d = c->D;
    uint16_t ox = rd16(d + 0x0C), oy = rd16(d + 0x0F);
    const uint8_t *t = g_rom + 0x4D02 + x;   /* $00:CD02 + X */
    uint16_t a0 = (uint16_t)(t[0] | t[1] << 8), b0 = (uint16_t)(t[2] | t[3] << 8);
    uint16_t a1 = (uint16_t)(t[4] | t[5] << 8), b1 = (uint16_t)(t[6] | t[7] << 8);
    if ((uint16_t)(cx + 0x80 - ox + a0) >= b0) return;
    if ((uint16_t)(cy + 0x80 - oy + a1) >= b1) return;
    c->_flag_C = 0;
    redirect(0x039210);
}

uint32_t *s_v1buf;                         /* P1's view without the HUD (lines < SPLIT_HUD_H) */
int s_v1ok, s_v1cx, s_v1cy;
static uint8_t s_hudmask[1024 * SPLIT_HUD_H];   /* 1 = HUD pixel, from the last fresh P1 view */
int s_v2ok, s_v2w, s_v2dx, s_v2dy, s_v2sx;   /* P2's view (MickeyCoopView2Render) */
uint32_t *s_v2buf;
int mid_pass(void) { return g_ram[CO_INP2] || g_ram[CO_ESWAP] || s_spawn2 || s_build2; }
void split_frame(void)
{
    /* Not before both players have landed once in this level (1-1's drop
     * from the sky): a player is settled when his y has not changed for
     * SETTLE frames. */
    static int settled, still[2], lasty[2];
    /* A lag frame can end in the middle of P2's pass (or an object's turn
     * that sees her, or her spawn pass): slot 0 and the camera are hers
     * then. Keep the last frame's split as it was. */
    if (mid_pass()) return;
    if (!s_in_level) { settled = 0; still[0] = still[1] = 0; }
    if (!settled && s_in_level) {
        for (int p = 0; p < 2; p++) {
            int y = rd16((p ? CO_REC : REC) + 0x0F);
            still[p] = (alive(p) && y == lasty[p]) ? still[p] + 1 : 0;
            lasty[p] = y;
        }
        if (still[0] >= 8 && still[1] >= 8) settled = 1;
    }
    if (!s_split || !s_in_level || !settled || !in_view(0) || !in_view(1) || MickeyWsBoss()) { s_split_view = 0; return; }
    int e = MickeyWsExtra();
    /* P1 at his place in the game's frame; P2 in hers (P2's view) */
    s_split_a = (int16_t)(rd16(REC + 0x0C) - rd16(0x1DB5));
    s_split_b = (int16_t)(rd16(CO_REC + 0x0C) - rd16(0x1DB5));
    int sx = s_split_b + e, sy = (int16_t)(rd16(CO_REC + 0x0F) - rd16(0x1DB9));
    int fw = 256 + 2 * e, m = s_split_view ? 8 : 0;   /* hysteresis */
    /* vertical: only when she is really off the screen (the HUD may cover
     * her for a moment), not as soon as she stands a little higher */
    int inside = sx > 24 + m && sx < fw - 24 - m && sy > 16 + m && sy < 216 - m;
    s_split_view = !inside;
}

static int s_warn[2], s_warn_x[2], s_warn_y[2], s_warn_t;
void split_warn_frame(void)
{
    s_warn[0] = s_warn[1] = 0;
    s_warn_t++;
    if (!s_dist_balloon) return;
    if (!s_split || !s_in_level || !alive(0) || !alive(1) || g_ram[CO_EV] || g_ram[0x1D8D] || g_ram[CO_GRACE]) return;
    int e = MickeyWsExtra(), cam = rd16(0x1AF1);
    int lo = cam + 20 - e + SPLIT_WARN, hi = cam + 236 + e - SPLIT_WARN;
    int x[2] = { rd16(REC + 0x0C), rd16(CO_REC + 0x0C) }, y[2] = { rd16(REC + 0x0F), rd16(CO_REC + 0x0F) };
    for (int p = 0; p < 2; p++) {
        int o = 1 - p;
        if ((x[o] >= hi && x[p] < x[o]) || (x[o] <= lo && x[p] > x[o])) s_warn[p] = 1;
        int dy = y[p] - y[o];
        if (dy < 0) dy = -dy;
        if (dy > s_vlim - SPLIT_WARN) s_warn[p] = 1;
        s_warn_x[p] = (int16_t)(x[p] - rd16(0x1DB5)) + e;
        s_warn_y[p] = (int16_t)(y[p] - rd16(0x1DB9));
    }
}

static void put_px(uint8_t *dst, size_t pitch, int fw, int fh, int x, int y, uint32_t c)
{
    if (x < 0 || y < 0 || x >= fw || y >= fh) return;
    ((uint32_t *)(dst + (size_t)y * pitch))[x] = c;
}

static void draw_warn(uint8_t *dst, size_t pitch, int fw, int fh)
{
    if ((s_warn_t >> 3) & 1) return;                       /* blink */
    for (int p = 0; p < 2; p++) {
        if (!s_warn[p]) continue;
        int cx = s_warn_x[p], top = s_warn_y[p] - 52;
        if (top < SPLIT_HUD_H + 2) top = SPLIT_HUD_H + 2;
        /* 4x13 glyph: bar 9, gap 2, dot 2; 1-px black outline */
        for (int yy = -1; yy <= 13; yy++)
            for (int xx = -3; xx <= 2; xx++) put_px(dst, pitch, fw, fh, cx + xx, top + yy, 0xFF000000u);
        for (int yy = 0; yy < 13; yy++) {
            if (yy == 9 || yy == 10) {
                for (int xx = -3; xx <= 2; xx++) put_px(dst, pitch, fw, fh, cx + xx, top + yy, 0xFF000000u);
                continue;
            }
            for (int xx = -2; xx <= 1; xx++) put_px(dst, pitch, fw, fh, cx + xx, top + yy, 0xFFF8E820u);
        }
    }
}

int MickeyCoopSplitActive(void) { return s_split_view || s_warn[0] || s_warn[1]; }

/* $01:E500: the player is held inside the stock view, camera + [$00:C78B+X]
 * .. camera + [$00:C78D+X] (X = $1995; 0 = 16..240). With the wide field
 * the players may use it all, but never past the level's ends (camera
 * 0..$1D82, $01:C565). D = the player's record. */
/* A camera lock ahead: a mid-boss controller waiting at $02:91DD (LDA $1AF1 /
 * CMP $40) or a stage boss's controller (kind $6C, $03:E6B9). Only P1's camera
 * ($1AF1) sets them off, so P2 must not walk past P1's screen meanwhile, or
 * she skips the fight and can take the exit behind it. */
static int s_lockwait_frame = -100;
void on_lock_wait(CpuState *c, uint32_t pc) { (void)c; (void)pc; s_lockwait_frame = snes_frame_counter; }

/* The lock itself waits for both players: a living player who is not on
 * P1's screen (camera - e + 16 .. camera + 240 + e) holds it back, so a
 * fight never starts with the partner left behind. $02:91E8 is the mid-boss
 * controller's "camera reached" exit (its wait: BRK at $02:91E4, then back to
 * the test); the stage bosses wait the same way in bank $03 (k_lock_go). */
static int arena_cam(void);
static int both_near_at(int cam)
{
    if (!s_coop_on || !g_ram[CO_ACTIVE]) return 1;
    int e = MickeyWsExtra(), a = arena_cam();
    for (int p = 0; p < 2; p++) {
        if (!alive(p) || pl(p)[PL_PARKED]) continue;
        int x = rd16(rec_of(p) + 0x0C);
        if (x < cam + 16 - e || x > cam + 240 + e) return 0;
        /* and inside the arena's own 4:3 screen, not just in the wide
         * margin before it: in the short stages ($1C, $1D, $1F) the level's
         * start is in that margin, and one player alone set the fight off */
        if (a >= 0 && x < a + 8) return 0;
    }
    return 1;
}
static int both_near(void) { return both_near_at(rd16(0x1AF1)); }

/* Every camera lock in the game, by stage ($02AD): the camera x its
 * controller waits for, and the controller's object types while it waits.
 * (From the object lists at $02:DDF0 and each controller's code; the final
 * boss, stage $1B, is one screen and has no lock.)
 *   $74 mid-boss controller, $02:91C9: x = word $00:D448[+$07]
 *   $B5 its maker in stages $01/$1D, $08:FC74;  $5D in $05/$1C, $03:DBBD
 *   $49 stage $03's boss, $03:CC22;  $6C the others, $03:E43C
 *   $94 stage $08's scroll, $02:BA7C;  $8C stages $08/$1F, $02:B082 */
static const struct { uint8_t stage, types[2]; uint16_t cam; } k_arena[] = {
    { 0x01, { 0xB5, 0x74 }, 0xC00 }, { 0x03, { 0x49, 0x49 }, 0x100 },
    { 0x05, { 0x5D, 0x74 }, 0x530 }, { 0x07, { 0x6C, 0x6C }, 0x300 },
    { 0x08, { 0x8C, 0x8C }, 0x300 }, { 0x0B, { 0x6C, 0x6C }, 0x200 },
    { 0x0F, { 0x6C, 0x6C }, 0x100 }, { 0x13, { 0x6C, 0x6C }, 0x100 },
    { 0x1C, { 0x5D, 0x74 }, 0x080 }, { 0x1D, { 0xB5, 0x74 }, 0x080 },
    { 0x1F, { 0x8C, 0x8C }, 0x080 },
};
static int arena_cam(void)                       /* -1: no lock in this stage */
{
    for (unsigned i = 0; i < sizeof k_arena / sizeof *k_arena; i++)
        if (k_arena[i].stage == g_ram[0x02AD]) return k_arena[i].cam;
    return -1;
}

int MickeyArenaCam(void) { return arena_cam(); }   /* widescreen.c */

/* Fights that begin when their object spawns, not at the lock (music, the
 * enemy's entrance): P2's own spawner reached them with P1 far behind, and
 * the wide spawn window well before the arena. Their first turn ($5D
 * $03:DBBD, $8C $02:B082) is put off, state $0C = "not started", until P1's
 * camera is at the lock and both players are there. $03:911B goes on with
 * the object loop. */
void on_fight_init(CpuState *c, uint32_t pc)
{
    (void)pc;
    int a = arena_cam();
    if (!s_coop_on || !g_ram[CO_ACTIVE] || a < 0 || g_ram[0x1D8D]) return;
    if (rd16(0x1AF1) >= a && both_near()) return;
    g_ram[c->D] = 0x0C;
    redirect(0x03911B);
}
/* $08:FCB2: stage $01's mid-boss is made when "the player" is past x $C80,
 * y $800; the object's turn may have seen P2 alone. $FCA0 = its wait. */
void on_b5_go(CpuState *c, uint32_t pc)
{
    (void)c; (void)pc;
    if (!both_near()) redirect(0x08FCA0);
}
/* $02:BAC8: stage $08 locks at camera $300; $BAD0 = the rest of the turn. */
void on_scroll_lock(CpuState *c, uint32_t pc)
{
    (void)c; (void)pc;
    if (!both_near()) redirect(0x02BAD0);
}

const uint32_t k_lock_go[LOCK_N][2] = {
    { 0x0291E8u, 0x0291E4u },          /* mid-boss controller */
    { 0x03E45Du, 0x03E453u },          /* stage bosses: camera >= $300 */
    { 0x03E4E6u, 0x03E4DCu },          /*   >= $100 */
    { 0x03E621u, 0x03E617u },          /*   >= $200 */
    { 0x03E6C1u, 0x03E6B7u },          /*   >= $100 (kind $6C) */
    { 0x03CC2Bu, 0x03CC22u },          /*   high byte >= 1 (then camera x = $100) */
};
void on_lock_go(CpuState *c, uint32_t pc)
{
    (void)c;
    /* (not s_lockwait_frame: its clamp would pull P2 onto P1's screen and
     * start the fight at once; she has to come back herself) */
    if (both_near()) return;
    for (int i = 0; i < LOCK_N; i++)
        if (k_lock_go[i][0] == pc) { redirect(k_lock_go[i][1]); return; }
}
int lock_pending(void)
{
    if (g_ram[0x1D8D] || snes_frame_counter - s_lockwait_frame <= 2) return 1;
    for (unsigned i = 0; i < sizeof k_arena / sizeof *k_arena; i++) {
        if (k_arena[i].stage != g_ram[0x02AD]) continue;
        for (int n = 1; n < 31; n++) {
            uint32_t b = 0x490 + 0x50 * n;
            if (g_ram[b] && (g_ram[b + 6] == k_arena[i].types[0] || g_ram[b + 6] == k_arena[i].types[1])) return 1;
        }
    }
    return 0;
}

/* P1 out, the game's camera is P2's (cx), kept a margin short of the level's
 * end: where the lock is that end she would never start the fight. Once she
 * is on the arena's screen, ease from old onto it. */
int lock_reach_cam(int old, int cx)
{
    int a = arena_cam();
    if (a < 0 || cx >= a || !lock_pending() || !both_near_at(a)) return cx;
    if (old < cx) old = cx;
    return old + 3 < a ? old + 3 : a;
}

/* Everybody on the arena's screen, the lock still waiting: keep the camera's
 * y off a page the arena lacks above it (stage $07: only y $100 is there).
 * With y a little less, the room test pushed x back out of the arena, and
 * the fight never started (P2 alone, P1 out of lives). */
void lock_cam_y(void)
{
    int a = arena_cam();
    if (!s_in_level || a < 0 || g_ram[0x1D8D] || !lock_pending() || !both_near_at(a)) return;
    int y = rd16(0x1AF5);
    if (page_missing(a, y) && !page_missing(a, y + 255)) wr16(0x1AF5, (uint16_t)((y & ~0xFF) + 0x100));
}

/* One view, stage $08's mid-boss ($8C) waiting, both on its screen: the
 * midpoint could stop a pixel short of the lock. */
int lock_pull_cam(int cam)
{
    int a = arena_cam();
    return g_ram[0x02AD] == 0x08 && cam < a && lock_pending() && both_near_at(a) ? a : cam;
}

/* The camera P1 may take (from old to cam) with a lock ahead: up to it, not
 * onto it, until the partner would be on the arena's screen too. */
int lock_hold_cam(int old, int cam)
{
    int a = arena_cam();
    if (a < 0 || cam < a || cam <= old || !lock_pending() || both_near_at(cam)) return cam;
    return old >= a ? old : a - 1;
}

int MickeyCoopLockPending(void) { return lock_pending(); }   /* debug_collision.c */
int MickeyCoopCam2(int *cx, int *cy)                        /* debug_collision.c */
{
    if (!cam2_on() || !s_split_view) return 0;
    cam2_pos(cx, cy);
    return 1;
}

int MickeyClampIndex(const CpuState *cpu)   /* X at $01:E502 (also widescreen.c) */
{
    return (cpu->P & 0x10) ? g_ram[0x1995] : rd16(0x1995);
}
void on_screen_clamp(CpuState *cpu, uint32_t pc)
{
    (void)pc;
    /* LDX $1995 reads $1996 too only with a 16-bit index; the fruit's slide
     * sets $1996 (INC at $01:D2C6/$D427) with an 8-bit one, and bailing then
     * clamped P2 to P1's camera (a jump of up to her distance from him). */
    if (!s_split || MickeyClampIndex(cpu)) return;
    int e = MickeyWsExtra();
    int cam = rd16(0x1AF1), cmax = rd16(0x1D82);
    if (g_ram[CO_INP2] && !MickeyWsBoss()) {
        /* P2 is free of P1's screen, but not of the level's ends, nor of
         * P1's screen while a camera lock waits ahead */
        int lo = 16, hi = cmax + 240;
        if (lock_pending()) {                      /* not past P1's screen, nor past the arena's */
            int a = arena_cam(), h = cam + 240 + e;
            if (a >= 0 && h < a + 240) h = a + 240;
            if (hi > h) hi = h;
        }
        uint32_t a = (uint32_t)cpu->D + 0x0C;
        int x = rd16(a);
        if (x < lo) x = lo;
        else if (x > hi) x = hi;
        /* nor into a page the level lacks (save0: 1-2's lower right, x >= $600
         * below y $100): stock, the camera never shows one and the screen's
         * edge holds the player out; here she has no such edge. Held at the
         * side of the page she is on. */
        int y = rd16((uint32_t)cpu->D + 0x0F) - 8;
        if (page_missing(x, y)) {
            int p = x & ~0xFF;
            if (!page_missing(p - 1, y)) x = p - 8;
            else if (!page_missing(p + 0x100, y)) x = p + 0x100 + 8;
        }
        wr16(a, (uint16_t)x);
        redirect(0x01E51D);
        return;
    }
    if (e <= 0 && !g_ram[CO_INP2]) return;     /* P1 at 4:3: the stock clamp */
    int lo = cam + 16 - e, hi = cam + 240 + e;   /* a boss fight: both on the one screen */
    if (lo < 16) lo = 16;
    if (hi > cmax + 240) hi = cmax + 240;
    uint32_t a = (uint32_t)cpu->D + 0x0C;
    int x = rd16(a);
    if (x < lo) wr16(a, (uint16_t)lo);
    else if (x > hi) wr16(a, (uint16_t)hi);
    redirect(0x01E51D);                            /* SEP #$20 : RTS */
}

void MickeyCoopSplitDraw(uint8_t *dst, size_t pitch, int fw, int fh)
{
    if (s_split) draw_warn(dst, pitch, fw, fh);            /* before the halves move */
    if (!s_split_view || fw < 64 || fw > 1024) return;
    int e = (fw - 256) / 2, half = fw / 2;
    int two = s_v2ok && s_v2buf && s_v2w == fw;          /* P2's own view rendered */
    if (!two) return;                                  /* not yet: one view */
    /* each half centred on its player, inside its field */
    int L = s_split_a + e - half / 2;
    /* P2's x in the field s_v2buf holds, from the build that drew it: her
     * place now minus the cameras' difference would be off by however far
     * P1's camera moved since, and her half shook while he walked. */
    int R = (two ? s_v2sx : s_split_b) + e - half / 2;
    if (L < 0) L = 0; if (L > fw - half) L = fw - half;
    if (R < 0) R = 0; if (R > fw - half) R = fw - half;
    static uint32_t row[1024];
    /* HUD lines: each half from a view drawn without the HUD; a pixel where
     * the game's frame differs from P1's HUD-less one is HUD, kept as is */
    int fresh = rd16(0x1AF1) == s_v1cx && rd16(0x1AF5) == s_v1cy;
    if (s_v1ok && s_v1buf) for (int y = 0; y < SPLIT_HUD_H && y < fh; y++) {
        uint32_t *p = (uint32_t *)(dst + (size_t)y * pitch);
        const uint32_t *n1 = s_v1buf + (size_t)y * fw, *n2 = s_v2buf + (size_t)y * fw;
        memcpy(row, p, (size_t)fw * 4);
        uint8_t *mk = s_hudmask + (size_t)y * 1024;
        for (int x = 0; x < fw; x++) {
            /* P1's HUD-less view kept from an earlier frame (lag frame mid
             * pass) is from another camera: diffing it would call the whole
             * scrolled band HUD. Use the last fresh mask then. */
            if (fresh) mk[x] = row[x] != n1[x];
            if (mk[x]) { p[x] = row[x]; continue; }
            p[x] = x < half ? n1[L + x] : n2[R + x - half];
            if (x == half - 2 || x == half + 1) p[x] = 0xFF101010u;
            else if (x == half - 1 || x == half) p[x] = 0xFFE8E8E8u;
        }
    }
    for (int y = SPLIT_HUD_H; y < fh; y++) {
        uint32_t *p = (uint32_t *)(dst + (size_t)y * pitch);
        const uint32_t *q = two ? s_v2buf + (size_t)y * fw : row;
        memcpy(row, p, (size_t)fw * 4);
        memcpy(p, row + L, (size_t)half * 4);
        memcpy(p + half, q + R, (size_t)(fw - half) * 4);
        p[half - 2] = p[half + 1] = 0xFF101010u;    /* divider */
        p[half - 1] = p[half] = 0xFFE8E8E8u;
    }
}
