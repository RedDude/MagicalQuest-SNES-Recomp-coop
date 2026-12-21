/* Co-op mod, object-loop slots: whose turn an object runs in, camera in/out, bump (split out of coop.c).
 * Shared declarations: coop_internal.h. */
#include "coop_internal.h"

static signed char s_grab_p[32] = { -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
                                    -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1 };
static int s_grab_n = -1;              /* the fish whose turn is running */
static int s_turn_p = -1;              /* player the current object's turn saw (-1: not chosen) */
static uint32_t s_obj_free;            /* free slots when the current object's turn began */
static int s_obj_owner;

void on_slot_start(CpuState *cpu, uint32_t pc24)
{
    (void)pc24;
    uint16_t d = cpu->D;
    if (d < 0x0490 || d >= 0x0E90 || (d - 0x0490) % 0x50) return;
    int n = (d - 0x0490) / 0x50;
    if (n == 0) {                       /* a player's pass: note the free slots */
        for (int i = 1; i < 32; i++) {
            g_ram[CO_SNAP + i] = g_ram[0x0490 + i * 0x50];
            if (!g_ram[CO_SNAP + i]) { set_owner(i, 0); s_grab_p[i] = -1; }
        }
        if (s_coop_on) ev_pass();
        return;
    }
    s_turn_p = -1;
    s_ev_ctx = 0;
    s_ev_0383 = g_ram[0x0383];
    /* Objects an object spawns in its turn (the magician's sparkles, the
     * water drops) get its owner: note the free slots now. */
    s_obj_free = 0;
    for (int i = 1; i < 32; i++) if (!g_ram[0x0490 + i * 0x50]) s_obj_free |= 1u << i;
    s_obj_owner = owner_p2(n) ? 2 : owner_p1(n) ? 1 : 0;
    if (n == 31) {                      /* the hooks: each runs with its player (on_slot_end) */
        s_obj_owner = g_ram[CO_INP2] ? 2 : 1;
        return;
    }
    if (!g_ram[CO_ACTIVE] || g_ram[CO_INP2] || g_ram[CO_ESWAP] || !g_ram[d]) return;
    const uint8_t *e = g_ram + d;
    int use2;
    /* The fish ($5C) carries the player it caught: its turn keeps that one,
     * dead or not, or it grabs the partner (anywhere) and drags him too. */
    if (e[6] == GRAB_TYPE && s_grab_p[n] >= 0 && !alive(s_grab_p[n])) {
        /* its catch died: it goes away (the stock delete, $03:92C9 via
         * $92B1), or the balloon would pop right back into its mouth */
        s_grab_p[n] = -1;
        redirect(0x0392B1);
        return;
    }
    if (e[6] == GRAB_TYPE && s_grab_p[n] >= 0) use2 = s_grab_p[n];
    else if (owner_p2(n)) use2 = 1;
    else if (owner_p1(n)) use2 = 0;
    else if (g_ram[CO_EV]) use2 = ev_player() == 1;   /* the event's player only */
    else if (!alive(1)) use2 = 0;
    else if (!alive(0)) use2 = 1;
    else {
        int d1 = dist(REC, e), d2 = dist(CO_REC, e);
        use2 = d2 < d1;
        /* The enemy's touch test only ever sees one player. If the chosen one
         * is blinking (invincible) the touch is wasted, so a vulnerable partner
         * within reach takes the turn instead. */
        int inv1 = (g_ram[REC + 0x08] & 0x10) || g_ram[INVULN];
        int inv2 = (g_ram[CO_REC + 0x08] & 0x10) || g_ram[CO_INV2];
        if (use2 && inv2 && !inv1 && d1 < 96) use2 = 0;
        else if (!use2 && inv1 && !inv2 && d2 < 96) use2 = 1;
    }
    if (s_snd_trace > 1) fprintf(stderr, "slot %d type %02X use2=%d d1=%d d2=%d\n", n, e[6], use2, dist(REC, e), dist(CO_REC, e));
    s_turn_p = use2;
    if (e[6] == GRAB_TYPE) s_grab_n = n;
    if (!use2) return;
    s_ev_ctx = 1;
    swap_p2_context();
    /* her pad too: doors ($02:834B) and the like read $02D1/$02D3 */
    memcpy(g_ram + CO_EPAD, g_ram + 0x02D0, 10);
    select_pad2();
    if (g_ram[CO_EV] == 2)                  /* her event: Mickey's Start skips it too */
        wr16(0x02D2, (uint16_t)(rd16(0x02D2) | (rd16(0x02CC) & 0x1000)));
    g_ram[CO_ESWAP] = 1;
    s_eswap_q = g_ram[GFXQ];
}

static void on_slot_end_body(CpuState *cpu, uint32_t pc24)
{
    (void)pc24;
    if (cpu->D == 0x0490) {
        for (int i = 1; i < 32; i++)
            if (!g_ram[CO_SNAP + i] && g_ram[0x0490 + i * 0x50]) set_owner(i, g_ram[CO_INP2] ? 2 : 1);
        return;
    }
    for (int i = 1; i < 32; i++)
        if ((s_obj_free >> i & 1) && g_ram[0x0490 + i * 0x50]) set_owner(i, s_obj_owner);
    s_obj_free = 0;
    if (s_coop_on && g_ram[CO_ACTIVE] && !g_ram[CO_EV] && s_ev_ctx >= 0 && g_ram[0x0383] > s_ev_0383 &&
        (g_ram[REC + 0x08] & 0x80)) {
        g_ram[CO_EV] = (uint8_t)(cur_player() + 1);
        fprintf(stderr, "coop: slot %d (type %02X) started an event for P%d\n",
                (cpu->D - 0x0490) / 0x50, g_ram[cpu->D + 6], cur_player() + 1);
    }
    s_ev_ctx = -1;
    if (s_grab_n >= 0) {                    /* the fish: did it catch the one it saw? */
        int n = s_grab_n; s_grab_n = -1;
        if (s_grab_p[n] < 0 && g_ram[cpu->D] && (g_ram[REC + 0x08] & 0x80)) s_grab_p[n] = (signed char)cur_player();
    }
    if (cpu->D == 0x0E40 && s_coop_on) {
        static int run2;
        static uint8_t q2;
        if (run2) {                         /* P2's hook had its turn: swap back */
            run2 = 0;
            /* her hook queues her body frames too (throw / pull poses), at
             * P1's player tiles ($6000-$61FF): Mickey garbled (save2) */
            gfxq_drop_player(q2);
            memcpy(g_ram + 0x02D0, g_ram + CO_EPAD, 10);
            swap_p2_context();
            return;
        }
        if (g_ram[CO_ACTIVE] && !g_ram[CO_INP2] && !g_ram[CO_ESWAP] && g_ram[CO_HOOK2]) {
            swap_p2_context();
            memcpy(g_ram + CO_EPAD, g_ram + 0x02D0, 10);
            select_pad2();
            q2 = g_ram[GFXQ];
            run2 = 1;
            interp_bridge_pre_opcode_redirect(0x03910F);
            return;
        }
    }
    if (!g_ram[CO_ESWAP]) return;
    g_ram[CO_ESWAP] = 0;
    gfxq_drop_player(s_eswap_q);           /* her objects (the climber's arm) upload her frames too */
    memcpy(g_ram + 0x02D0, g_ram + CO_EPAD, 10);
    swap_p2_context();
}

static int s_ride2;                    /* 0 none, 1 P1's extra test, 2 P2's */
void on_slot_end(CpuState *cpu, uint32_t pc24)
{
    if (s_ride2) {
        if (s_ride2 == 2) swap_p2_context();
        s_ride2 = 0;
        return;
    }
    uint16_t d = cpu->D;
    int used = s_turn_p;
    s_turn_p = -1;
    on_slot_end_body(cpu, pc24);
    if (!s_coop_on || used < 0 || d < 0x04E0 || d >= 0x0E90 || (d - 0x0490) % 0x50) return;
    if (!g_ram[d]) return;
    /* The touch handler runs once a slot, with one player's context: a
     * platform carries only that one and the partner falls through. Run its
     * landing test again with the other player. {type, entry, return - 1}:
     *   $2B  JSR $A66E from $9136 (RTS lands on $9139)
     *   $81  JSR ($8B92,X) from $912F -> $03:8F68 JSL $02:9E26 : RTS (lands
     *        on $9132, BRA $9139); only its landing part, $9E26-$9E6E: at
     *        $02:9E6F on_ride_cut returns (RTL) before the platform's own
     *        bookkeeping ($45/$47 delta, animation) runs a second time. */
    static const uint16_t k_ride[][3] = { { RIDE_TYPE, 0xA66E, 0x9138 }, { 0x81, 0x8F68, 0x9131 } };
    int r = -1;
    for (int i = 0; i < (int)(sizeof k_ride / sizeof k_ride[0]); i++) if (g_ram[d + 6] == k_ride[i][0]) r = i;
    if (r < 0) return;
    if (!g_ram[CO_ACTIVE] || g_ram[CO_INP2] || g_ram[CO_ESWAP] || g_ram[CO_EV]) return;
    int o = 1 - used;
    if (!alive(o) || dist(o ? CO_REC : REC, g_ram + d) > 0x80) return;
    if (o) swap_p2_context();
    if (g_ram[0x04AF] & 0x80) { if (o) swap_p2_context(); return; }   /* as $03:A62F / $02:9E33 */
    uint16_t sp = cpu->S;
    g_ram[sp] = (uint8_t)(k_ride[r][2] >> 8); g_ram[(uint16_t)(sp - 1)] = (uint8_t)k_ride[r][2];
    cpu->S = (uint16_t)(sp - 2);
    cpu->P |= 0x30; cpu->m_flag = cpu->x_flag = 1;   /* $A66E runs 8-bit (SEP #$30) */
    cpu->X &= 0xFF; cpu->Y &= 0xFF;
    s_ride2 = o ? 2 : 1;
    redirect(0x030000u | k_ride[r][1]);
}

/* $02:9E6F: end of the $81 platform's landing test (see on_slot_end) */
void on_ride_cut(CpuState *cpu, uint32_t pc24)
{
    (void)cpu; (void)pc24;
    if (s_ride2) redirect(0x029E9Au);      /* RTL */
}

static int s_cam_hold;
static uint16_t s_hold_cam[2];
void on_cam_in(CpuState *c, uint32_t pc)
{
    (void)c; (void)pc;
    if (!s_coop_on || !g_ram[CO_ACTIVE]) return;
    memcpy(g_ram + CO_CAM + 5, g_ram + 0x1AF1, 2);  /* camera before the update */
    int a0 = alive(0), a1 = alive(1);
    /* A stale vertical-only freeze ($1D8F set, $1D8D clear; seen in save5/7/8
     * with the camera stuck at Y $200 and Mickey above it). The stock game
     * freezes Y alone for a pit fall (he is below it); a living player
     * above a Y-frozen camera never happens, so it is a leftover: let the camera follow again. */
    if (a0 && g_ram[0x1D8F] && !g_ram[0x1D8D]) {
        int dy = (int16_t)(rd16(REC + 0x0F) - rd16(0x1AF5));   /* feet on the screen: 0..224 */
        if (dy < 0) {                      /* above it only */
            fprintf(stderr, "coop: stale Y camera freeze cleared (p1 y %04X, cam y %04X)\n", rd16(REC + 0x0F), rd16(0x1AF5));
            g_ram[0x1D8F] = 0;
        }
    }
    /* split, P1 falling off the screen: his half holds still until he is
     * gone, then the camera takes P2's place (on_cam_out) */
    s_cam_hold = s_split && s_in_level && a1 && !a0 && in_view(0);
    if (s_cam_hold) { s_hold_cam[0] = rd16(0x1AF1); s_hold_cam[1] = rd16(0x1AF5); return; }
    if (!a1) return;                       /* P1 (or nobody, stock freeze) */
    if (s_split && a0) return;             /* split: each player has a camera, the game's is P1's */
    memcpy(g_ram + CO_CAM, g_ram + REC + 0x0C, 2);
    memcpy(g_ram + CO_CAM + 2, g_ram + REC + 0x0F, 2);
    g_ram[CO_CAM + 4] = 1;
    int x = rd16(CO_REC + 0x0C), y = rd16(CO_REC + 0x0F);
    if (a0) { x = (x + rd16(REC + 0x0C)) / 2; y = (y + rd16(REC + 0x0F)) / 2; }
    wr16(REC + 0x0C, (uint16_t)x);
    wr16(REC + 0x0F, (uint16_t)y);
}

/* Enemy bump: $01:EAF3 JSL $03:F8DE, run in an enemy's turn when it touches
 * the player without hurting him (the spinning bug of the beanstalk boss):
 * it knocks him back (+$1A/+$1C speed, resume PC $01:D0DC). With two players
 * it shoves both apart all the time, so co-op skips it unless the "push"
 * option is on. */
int s_push = 0;
void on_bump(CpuState *c, uint32_t pc)
{
    (void)c; (void)pc;
    if (s_coop_on && !s_push) redirect(0x01EAF7);   /* the RTL after it */
}

static int stage_boss_waiting(void)
{
    for (int n = 1; n < 31; n++) {
        uint32_t b = 0x490 + 0x50 * n;
        if (g_ram[b] && g_ram[b + 6] == 0x6C) return 1;
    }
    return 0;
}

static void cam_out(uint32_t pc)
{
    if (s_cam_hold) {                      /* the camera as it was before the update */
        wr16(0x1AF1, s_hold_cam[0]); wr16(0x1AF5, s_hold_cam[1]);
        return;
    }
    /* Split, a camera lock (boss / mid-boss) ahead: only P1's camera sets it
     * off, so it stops just short of the lock until P2 is there as well;
     * both start the fight together. */
    if (s_split && s_in_level && alive(0) && alive(1) && !g_ram[0x1D8D])
        wr16(0x1AF1, (uint16_t)lock_hold_cam(rd16(CO_CAM + 5), rd16(0x1AF1)));
    /* Split, both players already on the arena's screen (camera at the
     * level's end, $1D82) while a stage boss's controller ($6C) waits for
     * that camera: P1's camera alone stops short of it (save3: Mickey at
     * the half-pipe's bottom, camera $F9 < $100, boss invisible). */
    if (s_split && s_in_level && !g_ram[0x1D8D] && stage_boss_waiting()) {
        int e = MickeyWsExtra(), cmax = rd16(0x1D82), cam = rd16(0x1AF1), ok = cam < cmax;
        for (int p = 0; p < 2 && ok; p++) {
            if (!alive(p) || pl(p)[PL_PARKED]) continue;
            int x = rd16(rec_of(p) + 0x0C);
            if (x < cmax + 16 - e || x > cmax + 240 + e) ok = 0;
        }
        if (ok) wr16(0x1AF1, (uint16_t)(cam + 3 < cmax ? cam + 3 : cmax));
    }
    if (!g_ram[CO_CAM + 4]) return;
    memcpy(g_ram + REC + 0x0C, g_ram + CO_CAM, 2);
    memcpy(g_ram + REC + 0x0F, g_ram + CO_CAM + 2, 2);
    g_ram[CO_CAM + 4] = 0;
    /* Split screen, P1 out (dying, waiting, balloon): the game's camera
     * takes P2's view at once instead of easing across the level, so the
     * picture is the one she already had and P1's balloon shows up by her. */
    if (s_split && !alive(0) && alive(1) && s_in_level && !g_ram[0x1D8D]) {
        int cx, cy;
        cam2_pos(&cx, &cy);
        cx = lock_reach_cam(rd16(CO_CAM + 5), cx);
        if (cx != rd16(0x1AF1) || cy != rd16(0x1AF5)) MickeyWsCamSnap();   /* the streaming rebuilds rows too */
        wr16(0x1AF1, (uint16_t)cx);
        wr16(0x1AF5, (uint16_t)cy);
        return;
    }
    /* Never scroll so far that the other player would be pushed: keep the
     * camera where both fit (before the level-bounds clamp at $C565). */
    /* $1D8D != 0: horizontal scroll frozen (boss arenas, $02:91EA etc.). */
    if (pc == CAM_OUT_PC && alive(0) && alive(1) && !g_ram[0x1D8D]) {
        int a = rd16(REC + 0x0C), b = rd16(CO_REC + 0x0C);
        int e = MickeyWsExtra();               /* widescreen margin, 0 = 4:3 */
        int lo = (a > b ? a : b) - 244 - e, hi = (a < b ? a : b) - 12 + e;
        int old = rd16(CO_CAM + 5);
        /* Our own target (the stock follow, fed the midpoint, alternated
         * between two values and shook the screen): centre the midpoint. */
        int cam = (a + b) / 2 - 128;
        /* A stage boss's controller (kind $6C) waits for the camera at the
         * level's end ($03:E6B7.., cam >= $1D82). The midpoint stops short
         * of it with both players in the arena (save3: $F9 < $100, boss
         * invisible until someone walked right): when both fit on the
         * arena's screen, the camera goes there. */
        int cmax = rd16(0x1D82);
        if (cmax >= lo && cmax <= hi && stage_boss_waiting()) cam = cmax;
        /* Stage $08: the same, its lock ($300) is short of the level's end. */
        else cam = lock_pull_cam(cam);
        if (lo <= hi) {
            int t = cam < lo ? lo : cam > hi ? hi : cam;
            int step = t - old;
            if (step > 3) step = 3;
            if (step < -3) step = -3;
            cam = old + step;
        } else cam = old;                      /* too far apart: hold */
        if (cam < 0) cam = 0;
        wr16(0x1AF1, (uint16_t)cam);
    }
}

void on_cam_out(CpuState *c, uint32_t pc)
{
    (void)c;
    cam_out(pc);
    if (s_coop_on && g_ram[CO_ACTIVE] && !s_cam_hold) lock_cam_y();
}
