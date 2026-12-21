/* Co-op mod, death, balloon respawn, event holds, ownership of slots, shared camera (split out of coop.c).
 * Shared declarations: coop_internal.h. */
#include "coop_internal.h"

int s_snd_trace;

uint8_t *pl(int p) { return g_ram + CO_PL(p); }
int cur_player(void) { return g_ram[CO_INP2] ? 1 : 0; }
/* Player p's record: whichever is in slot 0 right now. */
uint32_t rec_of(int p) { return (p == cur_player()) ? REC : CO_REC; }
int in_play(int p)
{
    if (p == 1 && !g_ram[CO_ACTIVE]) return 0;
    return pl(p)[PL_PHASE] <= PH_BALLOON;
}
int alive(int p) { return (p == 0 || g_ram[CO_ACTIVE]) && pl(p)[PL_PHASE] == PH_ALIVE; }
void redirect(uint32_t pc) { interp_bridge_pre_opcode_redirect(pc); }

/* Sound queue ($01:97FC: $030A+$0308 = A). $40-$EF are music ($42 = 1-1,
 * $4F = the death jingle), $F0+ commands ($F1 stops the music), lower ids
 * are effects. The last level music is kept so it can come back after a
 * co-op death jingle. */
void on_sound(CpuState *cpu, uint32_t pc24)
{
    (void)pc24;
    uint8_t a = (uint8_t)cpu->A;
    if (s_snd_trace) fprintf(stderr, "snd %02X\n", a);
    if (a >= 0x40 && a < 0xF0 && a != 0x4F) g_ram[CO_MUSIC] = a;
}

/* The hook above does not see every queued id (the level music, $42 in 1-1,
 * gets there without it), so between frames the ring itself is read: every
 * entry written since the last look ($0308 = write index). */
void music_watch(void)
{
    static int last = -1;
    int w = g_ram[0x0308] & 0x1F;
    if (last < 0) {                        /* first look (boot, save state): */
        last = w;                          /* newest music still in the ring */
        for (int i = 1; i <= 32 && !g_ram[CO_MUSIC]; i++) {
            uint8_t a = g_ram[0x030A + ((w - i) & 0x1F)];
            if (a >= 0x40 && a < 0xF0 && a != 0x4F) g_ram[CO_MUSIC] = a;
        }
        return;
    }
    for (; last != w; last = (last + 1) & 0x1F) {
        uint8_t a = g_ram[0x030A + last];
        if (a >= 0x40 && a < 0xF0 && a != 0x4F) g_ram[CO_MUSIC] = a;
    }
}

void queue_sound(uint8_t id)
{
    uint8_t x = g_ram[0x0308] & 0x1F;
    g_ram[0x030A + x] = id;
    g_ram[0x0308] = (uint8_t)((x + 1) & 0x1F);
}

void death_reset(void)
{
    memset(pl(0), 0, 8);
    memset(pl(1), 0, 8);
    g_ram[CO_RESTART] = 0;
    g_ram[CO_CAM + 4] = 0;
    g_ram[CO_FINAL2] = 0;
    g_ram[CO_HOLD2] = 0;
    g_ram[CO_SOFT] = 0;
}

/* $01:DF1D: hearts ran out. Decide what this death is. */
void on_death(CpuState *cpu, uint32_t pc24)
{
    (void)cpu; (void)pc24;
    if (!g_ram[CO_ACTIVE]) return;
    int p = cur_player();
    if (!in_play(1 - p)) { pl(p)[PL_PHASE] = PH_FINAL; return; }
    uint8_t lives = g_ram[LIVES];
    if (lives > 0 && lives < 0x80) { g_ram[LIVES] = (uint8_t)(lives - 1); pl(p)[PL_PHASE] = PH_DYING; }
    else { pl(p)[PL_PHASE] = PH_OUT; g_ram[LIVES] = 0xFF; }   /* this player's game over */
    fprintf(stderr, "coop: P%d down (%s), lives %d\n", p + 1,
            pl(p)[PL_PHASE] == PH_DYING ? "balloon" : "out", g_ram[LIVES]);
    g_ram[CO_FALL] = 0;
}

void on_pit(CpuState *cpu, uint32_t pc24)
{
    (void)cpu; (void)pc24;
    if (!s_coop_on || !g_ram[CO_ACTIVE]) return;
    int p = cur_player();
    if (pl(p)[PL_PHASE] != PH_ALIVE) return;
    if (!in_play(1 - p)) {
        pl(p)[PL_PHASE] = PH_FINAL;
        if (p == 1) { g_ram[CO_RESTART] = 1; g_ram[CO_FINAL2] = 1; park(p); }
        return;
    }
    uint8_t lives = g_ram[LIVES];
    if (lives > 0 && lives < 0x80) {
        g_ram[LIVES] = (uint8_t)(lives - 1);
        pl(p)[PL_PHASE] = PH_WAIT;
        wr16(CO_PL(p) + PL_TIMER, WAIT_FRAMES);
    } else { pl(p)[PL_PHASE] = PH_OUT; g_ram[LIVES] = 0xFF; wr16(CO_PL(p) + PL_TIMER, WAIT_FRAMES); }
    fprintf(stderr, "coop: P%d fell (%s), lives %d\n", p + 1,
            pl(p)[PL_PHASE] == PH_WAIT ? "balloon" : "out", g_ram[LIVES]);
    queue_sound(0xF1);                     /* as the hearts death: the music */
    queue_sound(0x4F);                     /* comes back with the balloon */
    for (int i = 0x19; i <= 0x20; i++) g_ram[REC + i] = 0;   /* no fall speed */
    park(p);
}

/* $03:9C44, a Mickey box released its item. If a player is down (hidden after
 * the fall, or out of lives) the box brings him back as a balloon at once (the
 * hidden wait cut short; hearts are refilled on the pop, no life is paid) and
 * the item drops as well. A balloon already floating, or a player still
 * falling, does not use the box: the item drops as usual. */
void on_box_item(CpuState *c, uint32_t pc)
{
    (void)c; (void)pc;
    if (!s_coop_on || !g_ram[CO_ACTIVE] || !g_ram[0x0288]) return;
    for (int p = 0; p < 2; p++) {
        uint8_t *s = pl(p);
        if (s[PL_PHASE] != PH_WAIT && s[PL_PHASE] != PH_OUT) continue;
        if (!s[PL_PARKED]) continue;       /* not hidden yet */
        s[PL_PHASE] = PH_WAIT;
        wr16(CO_PL(p) + PL_TIMER, 1);      /* the parked pass makes the balloon next frame */
        g_ram[CO_SOFT] &= (uint8_t)~(1u << p);
        fprintf(stderr, "coop: a box brings P%d back\n", p + 1);
        return;                            /* the item drops as usual, together with the balloon */
    }
}

void on_body_pal(CpuState *c, uint32_t pc)
{
    (void)c; (void)pc;
    if (s_coop_on && g_ram[CO_INP2]) interp_bridge_pre_opcode_redirect(0x01DC88);
}
void on_fx_load(CpuState *c, uint32_t pc)
{
    (void)c; (void)pc;
    if (!s_coop_on || !g_ram[CO_INP2]) return;
    /* P2's transformation: the tent's tiles went over the effect tiles, so
     * put P1's set back (P1's status is in CO_PSTATE during her pass). */
    int k = g_ram[CO_PSTATE + 4] & 3;
    if (s_fx_ok) {
        for (int i = 0; i < s_fx_pal_n[k]; i++) wr16(0xFD00u + s_fx_pal_dst[k] + i * 2u, s_fx_pal[k][i]);
        g_ram[0x03FA]++;
        unsigned q = g_ram[GFXQ];
        for (int t = 0; k && t < s_fx_ntiles[k] && q < 8; t++, q++) {
            uint8_t *e = g_ram + 0x0410 + q * 8;
            memcpy(e, s_fx_tiles[k][t], 7);
            e[7] = 0x80;
        }
        g_ram[GFXQ] = (uint8_t)q;
    }
    interp_bridge_pre_opcode_redirect(0x01DCF2);   /* INC $037E : RTS */
}

static int soft_death(void)
{
    uint8_t ph = pl(cur_player())[PL_PHASE];
    return g_ram[CO_ACTIVE] && (ph == PH_DYING || ph == PH_OUT);
}
void on_freeze(CpuState *c, uint32_t pc) { (void)c; (void)pc; if (soft_death()) redirect(0x01DF47); }

void park(int p)
{
    g_ram[REC + 0x08] = (uint8_t)((g_ram[REC + 0x08] & ~0x08) | 0x10);   /* hidden, untouchable */
    g_ram[0x0344] = 0;                     /* "being hit": blocks pause */
    pl(p)[PL_PARKED] = 1;
    redirect(PARK_PC);
}

/* $01:DF65: off the screen; stock fades out and restarts here. */
void on_fade(CpuState *cpu, uint32_t pc24)
{
    (void)cpu; (void)pc24;
    if (!g_ram[CO_ACTIVE]) return;
    int p = cur_player();
    uint8_t *s = pl(p);
    /* Keep falling ($DF5B: yield, move, DEC $40) until fully below the screen. */
    if ((s[PL_PHASE] == PH_DYING || s[PL_PHASE] == PH_OUT) &&
        (int16_t)(rd16(REC + 0x0F) - rd16(0x1AF5)) < 256 && g_ram[CO_FALL] < 240) {
        g_ram[CO_FALL]++;
        g_ram[REC + 0x40] = 1;
        redirect(0x01DF5B);
        return;
    }
    if (s[PL_PHASE] == PH_DYING) {
        s[PL_PHASE] = PH_WAIT;
        wr16(CO_PL(p) + PL_TIMER, WAIT_FRAMES);
        park(p);
    } else if (s[PL_PHASE] == PH_OUT) {
        wr16(CO_PL(p) + PL_TIMER, WAIT_FRAMES);   /* music back after the jingle */
        park(p);
    } else if (s[PL_PHASE] == PH_FINAL && p == 1) {
        g_ram[CO_RESTART] = 1;             /* P1's pass runs the stock end */
        g_ram[CO_FINAL2] = 1;              /* ... with her life ($DF90) */
        park(p);
    }
}

void on_swap(CpuState *c, uint32_t pc) { (void)c; (void)pc; if (s_coop_on) redirect(0x01DFB2); }
/* $01:DF90 DEC $0372 / $01:DF93 BPL: when P2 died last, the life is hers. */
void on_lives_dec(CpuState *c, uint32_t pc)
{
    (void)c;
    if (!s_coop_on || !g_ram[CO_FINAL2]) return;
    swap_lives();
    if (pc == 0x01DF93u) g_ram[CO_FINAL2] = 0;
}
/* Level clear ($01:C996) and the game-over screen ($00:B4F2) swap players in
 * alternating 2P; co-op keeps P1 as P1. */
void on_clear_swap(CpuState *c, uint32_t pc) { (void)c; (void)pc; if (s_coop_on) redirect(0x01C9A7); }
void on_continue(CpuState *c, uint32_t pc)
{
    (void)c; (void)pc;
    if (!s_coop_on) return;
    g_ram[CO_L2RESET] = 1;
    redirect(0x00B4F7);
}
void on_new_game(CpuState *c, uint32_t pc) { (void)c; (void)pc; g_ram[CO_L2RESET] = 1; g_ram[CO_PINIT] = 0; }
/* $01:84F7 JSR $854E places the carried object in slot 0's hands, after the
 * object loop, for P1 only. Run it again with P2's context when she carries. */
void on_hold(CpuState *c, uint32_t pc)
{
    (void)c; (void)pc;
    if (!s_coop_on || s_spawn2) return;
    if (g_ram[CO_HOLD2]) { swap_p2_context(); g_ram[CO_HOLD2] = 0; return; }
    if (!g_ram[CO_ACTIVE] || !g_ram[CO_G2 + 0x10 + 0x11] || pl(1)[PL_PARKED]) return;   /* P2's $1961 */
    swap_p2_context();
    g_ram[CO_HOLD2] = 1;
    redirect(0x0184F7);
}

static uint8_t s_door_area, s_door_flag;

void on_wall(CpuState *c, uint32_t pc)
{
    (void)c; (void)pc;
    if (!s_coop_on || !g_ram[CO_ACTIVE] || !alive(1)) return;
    if (g_ram[0x02C4] | g_ram[0x02AD]) return;
    if (rd16(CO_REC + 0x0F) < 0x0200 && rd16(CO_REC + 0x0C) >= 0x02C4)
        wr16(CO_REC + 0x0C, 0x02C4);
}

void on_door_call(CpuState *c, uint32_t pc)
{
    (void)c; (void)pc;
    if (g_ram[CO_DOOR2]) return;                    /* re-entry for P2: keep P1's snapshot */
    s_door_area = g_ram[0x02AC];
    s_door_flag = g_ram[0x0383];
}

void on_door_done(CpuState *c, uint32_t pc)
{
    (void)c; (void)pc;
    if (!s_coop_on) return;
    if (g_ram[CO_DOOR2]) {                          /* P2's pass is over: swap back */
        swap_p2_context();
        g_ram[CO_DOOR2] = 0;
        return;
    }
    if (!g_ram[CO_ACTIVE] || !alive(1) || pl(1)[PL_PARKED]) return;
    if (g_ram[0x02AC] != s_door_area || g_ram[0x0383] != s_door_flag) return;   /* P1 already left */
    swap_p2_context();
    g_ram[CO_DOOR2] = 1;
    redirect(DOOR_CALL_PC);
}

/* A save made after a stock swap ($0289 = 1): undo it ($01:8DFE). */
void fix_turn(void)
{
    if (!g_ram[0x0289]) return;
    swap_bytes(0x02A8, 0xC400, 0x20);
    swap_bytes(0x0362, 0xC480, 0x16);
    swap_bytes(CO_BASE + 0xF0, CO_BASE + 0xF1, 1);   /* coins.c HIGH / HIGH_OTHER */
    g_ram[0x0289] = 0;
    fprintf(stderr, "coop: undid an alternating-2P swap\n");
}
void on_gameover(CpuState *c, uint32_t pc) { (void)c; (void)pc; if (s_coop_on) redirect(0x009BB2); }

/* Tile attribute at a world point, as the game's point test $01:9E89
 * (see debug_collision.c): 0 = air, bit 6 = a thin ledge one can rise
 * through, anything else solid (blocks $01/$02, slopes $05/$06/$0A ...). */
static int tile_solid(int x, int y)
{
    if (x < 0 || y < 0) return 0;
    unsigned bi = (unsigned)((((y >> 8) + 1) << 5) & 0x1E0) | (unsigned)((((x >> 8) + 1) << 1) & 0x1E);
    uint16_t blk = rd16(0x1FC00u + bi);
    if (blk & 0x8000) blk = 0;
    uint16_t off = (uint16_t)(((y << 1) & 0x1E0) | ((x >> 3) & 0x1E));
    uint16_t mt = rd16(0x10000u + (uint16_t)(blk + off));
    uint8_t a = g_ram[0xC800u + (mt >> 3)];
    return a && !(a & 0x40);
}
/* The balloon with the player under it: x centre, y the feet, ~16 x 40 px */
static int balloon_hits(int x, int y)
{
    static const signed char k[][2] = { { -7, -1 }, { 6, -1 }, { -7, -20 }, { 6, -20 }, { -7, -39 }, { 6, -39 }, { 0, -30 } };
    for (int i = 0; i < 7; i++) if (tile_solid(x + k[i][0], y + k[i][1])) return 1;
    return 0;
}
/* Nearest free spot on the screen: up first, then out to each side. */
static void balloon_free_spot(int *px, int *py, int camx, int camy)
{
    int e = MickeyWsExtra();
    int lx = camx + 32 - e, hx = camx + 224 + e, ly = camy + 56, hy = camy + 200;
    for (int dx = 0; dx <= 256 + 2 * e; dx += 8)
        for (int s = 0; s < (dx ? 2 : 1); s++) {
            int x = *px + (s ? -dx : dx);
            if (x < lx || x > hx) continue;
            for (int y = *py; y >= ly; y -= 8) {
                if (y > hy) continue;
                if (!balloon_hits(x, y)) { *px = x; *py = y; return; }
            }
        }
}

/* Parked coroutine, once per pass of its player. */
void on_parked(CpuState *cpu, uint32_t pc24)
{
    (void)cpu; (void)pc24;
    int p = cur_player();
    uint8_t *s = pl(p);
    if (p == 0 && g_ram[CO_RESTART]) {
        g_ram[CO_RESTART] = 0;
        s[PL_PHASE] = PH_FINAL;
        s[PL_PARKED] = 0;
        redirect(FADE_PC);
        return;
    }
    int o = 1 - p;
    uint32_t orec = rec_of(o);
    uint16_t camx = rd16(0x1AF1), camy = rd16(0x1AF5);
    if (s[PL_PHASE] != PH_BALLOON) {
        /* Hidden: ride along with the partner, so anything that looks at
         * the player's position (scroll triggers, doors) sees him. */
        if (alive(o)) {
            wr16(REC + 0x0C, rd16(orec + 0x0C));
            wr16(REC + 0x0F, rd16(orec + 0x0F));
        }
        g_ram[REC + 0x08] = (uint8_t)((g_ram[REC + 0x08] & ~0x08) | 0x10);
        if (s[PL_PHASE] == PH_OUT) {       /* out for good: only the music comes back */
            uint16_t t = rd16(CO_PL(p) + PL_TIMER);
            if ((rd16(0x02D2) & 0x1000) && s_revive_cost >= 0 && MickeyCoinsGet() >= s_revive_cost) {
                /* Start with enough coins: pay, and back as a balloon (0 lives left) */
                MickeyCoinsSet(MickeyCoinsGet() - s_revive_cost);
                g_ram[LIVES] = 0;
                s[PL_PHASE] = PH_WAIT;
                wr16(CO_PL(p) + PL_TIMER, 1);
                g_ram[CO_SOFT] &= (uint8_t)~(1u << p);
                fprintf(stderr, "coop: P%d buys back for %d coins\n", p + 1, s_revive_cost);
            } else {
                if (t > 1) wr16(CO_PL(p) + PL_TIMER, (uint16_t)(t - 1));
                else if (t == 1) {
                    wr16(CO_PL(p) + PL_TIMER, 0);
                    if (g_ram[CO_MUSIC]) queue_sound(g_ram[CO_MUSIC]);
                }
                return;
            }
        }
        if (s[PL_PHASE] != PH_WAIT) return;
        uint16_t t = rd16(CO_PL(p) + PL_TIMER);
        if (t > 1) { wr16(CO_PL(p) + PL_TIMER, (uint16_t)(t - 1)); return; }
        /* Come back as a balloon near the top, above the partner. */
        int bx = alive(o) ? rd16(orec + 0x0C) : camx + 128;
        if (!alive(o) && g_ram[CO_SAFE + 4]) {
            /* Nobody alive: the camera stays where the last one left it (the
             * camera routine $01:C4C9 is off). Off the last firm ground's
             * screen, take the camera back there, like a split snap. */
            int sx = rd16(CO_SAFE), sy = rd16(CO_SAFE + 2);
            bx = sx;
            if (sx < camx || sx > camx + 256 || sy < camy + 96 || sy > camy + 208) {
                int cx = sx - 128, cy = sy - 0x90;
                int mx = rd16(0x1D82), my = rd16(0x1D84);
                if (cx > mx) cx = mx;
                if (cy > my) cy = my;
                if (cx < 0) cx = 0;
                if (cy < 0) cy = 0;
                camx = (uint16_t)cx; camy = (uint16_t)cy;
                wr16(0x1AF1, camx); wr16(0x1AF5, camy);
                MickeyWsCamSnap();
                fprintf(stderr, "coop: P%d balloon, camera back to %04X,%04X\n", p + 1, camx, camy);
            }
        }
        if (bx < camx + 24 - MickeyWsExtra()) bx = camx + 24 - MickeyWsExtra();
        if (bx > camx + 232 + MickeyWsExtra()) bx = camx + 232 + MickeyWsExtra();
        int by0 = camy + 72;
        balloon_free_spot(&bx, &by0, camx, camy);     /* never inside a wall */
        wr16(CO_PL(p) + PL_BX, (uint16_t)bx);
        wr16(CO_PL(p) + PL_BY, (uint16_t)by0);
        wr16(CO_PL(p) + PL_TIMER, 0);
        s[PL_PHASE] = PH_BALLOON;
        if (g_ram[CO_MUSIC] && !(g_ram[CO_SOFT] >> p & 1)) queue_sound(g_ram[CO_MUSIC]);   /* after the jingle */
        fprintf(stderr, "coop: P%d balloon\n", p + 1);
    }
    /* Balloon: the pad of the player whose pass this is is in $02D0. */
    uint16_t held = rd16(0x02D0), pressed = rd16(0x02D2);
    int ox = (int16_t)rd16(CO_PL(p) + PL_BX), oy = (int16_t)rd16(CO_PL(p) + PL_BY);
    int bx = ox, by = oy;
    uint16_t t = (uint16_t)(rd16(CO_PL(p) + PL_TIMER) + 1);
    wr16(CO_PL(p) + PL_TIMER, t);
    int dx = 0, dy = 0;
    if (held & 0x0200) { dx = -1; g_ram[REC + 0x15] |= 1; }
    if (held & 0x0100) { dx = 1; g_ram[REC + 0x15] &= (uint8_t)~1; }
    if (held & 0x0800) dy = -1;
    if (held & 0x0400) dy = 1;
    if (!(t & 31)) dy += (t & 32) ? 1 : -1;           /* gentle bob */
    /* Walls stop it, an axis at a time (it slides along them). One already
     * inside something (camera pushed it in) moves freely to get out. */
    int inside = balloon_hits(ox, oy);
    if (dx && (inside || !balloon_hits(bx + dx, by))) bx += dx;
    if (dy && (inside || !balloon_hits(bx, by + dy))) by += dy;
    /* Nobody alive: the game's camera is off ($01:C4C9 exits), so the
     * balloon pushes it, 1 px a frame like its own speed, or it could never
     * rise past the screen's top (1-2's beanstalk, save0). One balloon
     * leads: P1's, or P2's when P1 is not one. */
    if (!alive(o) && s_in_level && (p == 0 || pl(0)[PL_PHASE] != PH_BALLOON)) {
        int e = MickeyWsExtra();
        int ncx = camx, ncy = camy;
        if (by < camy + 72) ncy--;
        else if (by > camy + 184) ncy++;
        if (bx < camx + 48 - e) ncx--;
        else if (bx > camx + 208 + e) ncx++;
        if (ncy > rd16(0x1D84)) ncy = rd16(0x1D84);
        if (ncx > rd16(0x1D82)) ncx = rd16(0x1D82);
        if (ncy < 0) ncy = 0;
        if (ncx < 0) ncx = 0;
        camx = (uint16_t)ncx; camy = (uint16_t)ncy;
        wr16(0x1AF1, camx); wr16(0x1AF5, camy);
    }
    /* inside the split screen's "too far" edges (split_far), with room */
    if (bx < camx + 32 - MickeyWsExtra()) bx = camx + 32 - MickeyWsExtra();
    if (bx > camx + 224 + MickeyWsExtra()) bx = camx + 224 + MickeyWsExtra();
    if (by < camy + 56) by = camy + 56;
    if (by > camy + 200) by = camy + 200;
    if (!inside && balloon_hits(bx, by)) {            /* the screen edge pushed it into a wall */
        int fx = bx, fy = by;
        balloon_free_spot(&fx, &fy, camx, camy);
        bx = fx; by = fy;
    }
    wr16(CO_PL(p) + PL_BX, (uint16_t)bx);
    wr16(CO_PL(p) + PL_BY, (uint16_t)by);
    wr16(REC + 0x0C, (uint16_t)bx);
    wr16(REC + 0x0F, (uint16_t)by);
    /* hidden (the balloon with his face stands in), untouchable */
    g_ram[REC + 0x08] = (uint8_t)((g_ram[REC + 0x08] & ~0x08) | 0x10);
    int pop = (t >= BALLOON_MIN && (pressed & 0xC0C0)) || t >= BALLOON_MAX;
    if (!pop) return;
    /* Pop: full hearts, no fall speed, and the game's own end of a hit
     * (invincibility bit + $033F, blinking) puts him back in control. */
    if (!(g_ram[CO_SOFT] >> p & 1)) g_ram[0x02B1] = g_ram[0x02B0] ? g_ram[0x02B0] : 3;
    g_ram[CO_SOFT] &= (uint8_t)~(1u << p);
    g_ram[CO_GRACE] = 120;                               /* time to land and catch up */
    for (int i = 0x19; i <= 0x20; i++) g_ram[REC + i] = 0;
    g_ram[REC + 0x08] |= 0x18;                            /* shown again (still untouchable) */
    s[PL_PHASE] = PH_ALIVE;
    s[PL_PARKED] = 0;
    fprintf(stderr, "coop: P%d back\n", p + 1);
    redirect(0x01DEE4);
}

int s_split;
int s_revive_cost = 50;
int s_maxdist = -1, s_maxdist_ws = -1; /* shared screen: max px between players (4:3 / widescreen); <=0 = the screen width */

/* Before the passes: notice a parked player the game took back itself
 * (level end, cutscene), and keep the players inside the screen. */
void death_frame(void)
{
    for (int p = 0; p < 2; p++) {
        uint8_t *s = pl(p);
        if (!s[PL_PARKED]) continue;
        uint32_t r = p ? CO_REC : REC;
        uint16_t pc = rd16(r + 3);
        if (g_ram[r + 5] == 0x06 && pc >= 0xE1A0 && pc <= 0xE1A3) continue;
        s[PL_PARKED] = 0;
        s[PL_PHASE] = PH_ALIVE;
        g_ram[r + 0x08] |= 0x08;
    }
    /* Last firm ground: a living player whose feet kept the same Y for 8
     * frames. A balloon with nobody alive comes back there (on_parked),
     * not where the camera was left: following the last one down a deep
     * chasm (save0) it ended at the level's bottom, and the balloon, kept
     * inside that frozen screen, could never rise back to the ground. */
    {
        static uint16_t py[2];
        static uint8_t still[2];
        if (!s_in_level) g_ram[CO_SAFE + 4] = 0;
        for (int p = 0; p < 2; p++) {
            uint32_t r = p ? CO_REC : REC;
            uint16_t y = rd16(r + 0x0F);
            if (!s_in_level || !alive(p) || y != py[p]) still[p] = 0;
            else if (still[p] >= 8 || ++still[p] == 8) {
                wr16(CO_SAFE, rd16(r + 0x0C));
                wr16(CO_SAFE + 2, y);
                g_ram[CO_SAFE + 4] = 1;
            }
            py[p] = y;
        }
    }
    /* Only in play: the black screen between areas ($02AD = $41) walks the
     * player with INC $0C until the low byte is $50, from wherever he was,
     * with the camera at 0; a clamp there holds him at 244 forever. */
    if (alive(0) && alive(1) && s_in_level) {
        int e = MickeyWsExtra();
        int lo = rd16(0x1AF1) + 12 - e, hi = rd16(0x1AF1) + 244 + e;
        if (s_split) { split_far(lo, hi); return; }   /* split: P2 is free of P1's screen */
        for (int p = 0; p < 2; p++) {
            uint32_t r = p ? CO_REC : REC;
            int x = rd16(r + 0x0C);
            if (x < lo) wr16(r + 0x0C, (uint16_t)lo);
            else if (x > hi) wr16(r + 0x0C, (uint16_t)hi);
        }
        /* Leash (options "maxdist" / "maxdist_ws", MQ_COOP_DIST): at most
         * that many px apart horizontally; the one walking away is held by
         * the other. 4:3 and widescreen have their own value; <= 0 means
         * the screen width (hi - lo), which the clamp above already gives. */
        {
            int md = e ? s_maxdist_ws : s_maxdist;
            if (md > hi - lo) md = 0;
            if (md > 0 && !g_ram[0x1D8D]) {
                for (int p = 0; p < 2; p++) {
                    uint32_t r = p ? CO_REC : REC, o = p ? REC : CO_REC;
                    int x = rd16(r + 0x0C), ox = rd16(o + 0x0C);
                    if (x > ox + md) wr16(r + 0x0C, (uint16_t)(ox + md));
                    else if (x < ox - md) wr16(r + 0x0C, (uint16_t)(ox - md));
                }
            }
        }
    }
}

void swap_p2_context(void)
{
    swap_record();
    swap_pstate();
    { uint8_t t = g_ram[INVULN]; g_ram[INVULN] = g_ram[CO_INV2]; g_ram[CO_INV2] = t; }
    swap_lives();
    swap_globals();
    swap_hook();
    g_ram[CO_INP2] ^= 1;
}

int owner_p2(int n) { return (g_ram[CO_OWNER + (n >> 3)] >> (n & 7)) & 1; }
int owner_p1(int n) { return (g_ram[CO_OWNER1 + (n >> 3)] >> (n & 7)) & 1; }
/* v: 0 = nobody (enemies, items), 1 = P1, 2 = P2 */
void set_owner(int n, int v)
{
    uint8_t m = (uint8_t)(1u << (n & 7));
    g_ram[CO_OWNER + (n >> 3)] &= (uint8_t)~m;
    g_ram[CO_OWNER1 + (n >> 3)] &= (uint8_t)~m;
    if (v == 2) g_ram[CO_OWNER + (n >> 3)] |= m;
    if (v == 1) g_ram[CO_OWNER1 + (n >> 3)] |= m;
}

int dist(uint32_t rec, const uint8_t *e)
{
    int dx = (int16_t)(rd16(rec + 0x0C) - (uint16_t)(e[0x0C] | e[0x0D] << 8));
    int dy = (int16_t)(rd16(rec + 0x0F) - (uint16_t)(e[0x0F] | e[0x10] << 8));
    return (dx < 0 ? -dx : dx) + (dy < 0 ? -dy : dy);
}
