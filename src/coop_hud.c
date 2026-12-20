/* Co-op mod, HUD: per-player hearts, lives, costume icons, map and air gauges (split out of coop.c).
 * Shared declarations: coop_internal.h. */
#include "coop_internal.h"

/* Co-op HUD, in the style of the later co-op games: one block per player at
 * each side, one coin counter in the middle. Built every frame from the
 * game's own BG3 tiles in the HUD buffer ($7E:D800, 32 tiles a row, rows
 * 1-4); $03F0 is the game's HUD upload request.
 *
 *   cols 1-4    P1: the clock's brackets with the costume icon and "x lives"
 *               with the costume icon inside. cols 5-12: hearts (row 1, the
 *               6th-10th on row 2 after the lives), "x lives" (row 2) and the
 *               magic / water gauge (rows 3-4, as the bar draws it).
 *   cols 13-17  coin icon (15-16, rows 1-2), count on row 3.
 *   cols 19-30  P2, the same; "x lives" in the score's pink. In the normal
 *               outfit her face is drawn natively (coop_skin.c) in the frame.
 * Scores and the clock are not shown. The stock costume bar at the bottom
 * (rows 24-27) is removed; it is read first, because while P1 picks a costume
 * with L/R it is the only place the pick shows: the picked icon is coloured
 * there. The HUD icon shows the pick in grey (palette 4, as the bar does)
 * and the costume being worn in colour. For P2 grey means "transforming". */
int s_hud_mirror = 1;                /* option "hud": P1's block mirrored (default) */

static uint16_t hud_rd(int r, int c) { return rd16(HUD(r, c)); }
static int hud_wr(int r, int c, uint16_t v) { if (hud_rd(r, c) == v) return 0; wr16(HUD(r, c), v); return 1; }

/* Costume icons: top-left tile (row below = +$10) and colour palette.
 * 0 normal = Mickey's face, 1 magician, 2 firefighter, 3 climber. */
static const uint16_t kIcon[4] = { 0x206C, 0x2084, 0x2482, 0x3480 };   /* $84 glove, $80 green alpine hat */
static uint16_t s_bar[2][32];                /* last bar rows 25/26 the game drew */
static int s_bar_valid;

static int icon_costume(uint16_t t)
{
    for (int c = 0; c < 4; c++) if ((t & 0x3FF) == (kIcon[c] & 0x3FF)) return c;
    return -1;
}

/* P1's pick on the bar: an icon outside the round frame (the worn one,
 * preceded by $2076) drawn in colour. -1 = none. */
static int p1_pick(void)
{
    if (!s_bar_valid) return -1;
    for (int c = 1; c < 31; c++) {
        uint16_t t = s_bar[0][c];
        int k = icon_costume(t);
        if (k < 0 || s_bar[0][c + 1] != t + 1 || s_bar[0][c - 1] == 0x2076) continue;
        /* s_bar is only refreshed when the game redraws the bar, so after a
         * state load / transformation it can show an old pick. Trust it only
         * if the game's own pick ($0332 into the order nibbles $032E/F) agrees. */
        if (((t >> 10) & 7) != 4) {
            int i = g_ram[0x0332] & 3;
            int ram = (g_ram[0x032E + (i >> 1)] >> ((i & 1) * 4)) & 3;
            return k == ram ? k : -1;
        }
    }
    return -1;
}

/* Remove the stock bar (rows 24-27), keeping a copy of what it showed.
 * The game redraws parts of it (icons, or only the gauge) with its own
 * blank $2020; we blank with $0020, so any other value is a fresh write. */
static int strip_bar(void)
{
    int dirty = 0;
    for (int r = 24; r <= 27; r++)
        for (int c = 0; c < 32; c++) {
            uint16_t t = hud_rd(r, c);
            if (t == BLANK) continue;
            if (r == 25 || r == 26) { s_bar[r - 25][c] = t; s_bar_valid = 1; }
            wr16(HUD(r, c), BLANK);
            dirty = 1;
        }
    return dirty;
}

static void put_icon(uint16_t (*g)[32], int col, int costume, int grey, int native_face, uint16_t pal)
{
    static const uint16_t frame[4][4] = {
        { 0x2064, 0x0020, 0x0020, 0x6064 },   /* the clock's brackets */
        { 0x2074, 0,      0,      0x6074 },
        { 0x2065, 0,      0,      0x6065 },
        { 0x2075, 0xA073, 0xA073, 0x6075 },   /* the clock's bottom bar */
    };
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 4; c++)
            g[r][col + c] = (frame[r][c] && frame[r][c] != BLANK) ? (uint16_t)((frame[r][c] & ~0x1C00) | pal) : frame[r][c];
    uint16_t t = kIcon[costume & 3];
    if (grey) t = (uint16_t)((t & ~0x1C00) | ICON_GREY);
    for (int r = 0; r < 2; r++)
        for (int c = 0; c < 2; c++)
            g[r][col + 1 + c] = native_face ? BLANK : (uint16_t)(t + r * 0x10 + c);
}

/* Hearts as $01:F94F draws them: max($02B0,1) outlines ($8F), the first
 * $02B1 filled ($8E): 5 on row 1, the 6th-10th on row 2 after the lives. */
static void put_hearts(uint16_t (*g)[32], int col, int max, int n, int dir)
{
    if (max < 1) max = 1;
    if (max > 10) max = 10;
    if (n & 0x80) n = 0;
    for (int i = 0; i < max; i++)
        g[i < 5 ? 0 : 1][col + dir * (i % 5)] = i < n ? 0x248E : 0x248F;
}

static void put_lives(uint16_t (*g)[32], int col, uint16_t pal, int lives)
{
    if (lives >= 0x80) lives = 0;
    if (lives > 99) lives = 99;
    /* inside the bracket's bottom row: "x5", or "12" without the x */
    g[2][col] = (uint16_t)((lives >= 10 ? lives / 10 : 0x96) | pal);
    g[2][col + 1] = (uint16_t)((lives % 10) | pal);
}

/* Magic (magician, $02B7, kind $02B5) / water (firefighter, $02B9, kind
 * $02B6) gauge, as the bar draws it at $01:FD1F with the tables at
 * $00:ECD2-$ED19: 4 units a tile, full tiles $6B / $7B, partial $68-$6A /
 * $78-$7A, per-tile family and palette by kind; the row below is the same,
 * flipped vertically. */
static void put_gauge(uint16_t (*g)[32], int col, int costume, const uint8_t *st, int dir)
{
    static const uint8_t fam[2][8] = { { 0, 0, 0, 0, 1, 1, 1, 1 }, { 0, 0, 1, 1, 1, 1, 1, 1 } };
    static const uint16_t pal[2][8] = {
        { 0x0400, 0x0400, 0x0800, 0x0800, 0x0400, 0x0400, 0x0000, 0x0000 },
        { 0x0C00, 0x0C00, 0x0C00, 0x0C00, 0x0800, 0x0800, 0x0000, 0x0000 },
    };
    if (costume != 1 && costume != 2) return;
    int v = costume == 1 ? st[7] : st[9];
    int k = (costume == 1 ? st[5] : st[6]) & 1;
    for (int i = 0; i < 8 && v > 0; i++, v -= 4) {
        uint16_t base = fam[k][i] ? 0x2078 : 0x2068;
        uint16_t t = (uint16_t)((v >= 4 ? base + 3 : base + v - 1) | pal[k][i]);
        if (dir < 0) t |= 0x4000;            /* fills from the right */
        g[2][col + dir * i] = t;
        g[3][col + dir * i] = (uint16_t)(t | 0x8000);
    }
}

static void put_coins(uint16_t (*g)[32])
{
    g[0][15] = 0x206E; g[0][16] = 0x206F;
    g[1][15] = 0x207E; g[1][16] = 0x207F;
    int v = g_ram[0x02A8] * 100 + g_ram[0x02A9] * 10 + g_ram[0x02AA];
    if (MickeyCoinsUncapped() && g_ram[CO_BASE + 0xF0] <= 99) v += g_ram[CO_BASE + 0xF0] * 1000;
    char d[8];                               /* centred under the icon, pink like the stock count */
    int n = snprintf(d, sizeof d, "%d", v);
    for (int i = 0, c = 16 - (n + 1) / 2; i < n; i++) g[2][c + i] = (uint16_t)(0x2800 + d[i] - '0');
}

/* Balloons, drawn natively above the hands of a ballooning player. */
static void balloon_frame(void)
{
    for (int p = 0; p < 2; p++) {
        const uint8_t *s = pl(p);
        int on = g_ram[CO_ACTIVE] && s[PL_PHASE] == PH_BALLOON;
        int sx = (int16_t)(rd16(CO_PL(p) + PL_BX) - rd16(0x1DB5));
        int sy = (int16_t)(rd16(CO_PL(p) + PL_BY) - rd16(0x1DB9));
        uint16_t t = rd16(CO_PL(p) + PL_TIMER);
        MickeyCoopBalloon(p, on, sx, sy, t > BALLOON_MAX - 60);   /* feet: the balloon takes the body's place */
    }
}

/* World map: Minnie follows Mickey along his path. The map is main task
 * $A0 (slot 0 task id at $005C). Mickey's map sprite is the palette-4,
 * tile < $20 entries of the sprite buffer $7E:FA80 (two 8x8 over a 16x16).
 * His feet positions are kept in a ring at $7F:F2C0 (32 x {x,y}), pushed
 * only when he moves, and she stands TRAIL entries behind. */

static void map_frame(void)
{
    if (g_ram[0x005C] != 0xA0) {
        if (g_ram[MAP_ON]) { g_ram[MAP_ON] = 0; MickeyCoopMapLatch(0, 0, 0, 0, 0, 0); }
        return;
    }
    /* Mickey = the palette-4 entries with tiles $00-$7F: each costume has a
     * 32-tile block ($00 normal, $20 magician, $40 firefighter, $60 climber). */
    int x0 = 999, x1 = -999, y1 = -999, np = 0;
    MapPiece cur[MAP_PIECES];
    for (int i = 0; i < 128; i++) {
        const uint8_t *o = g_ram + 0xFA80 + i * 4;
        if (o[1] >= 224 || o[2] >= 0x80 || !(o[3] & 1) || ((o[3] >> 1) & 7) != 4) continue;
        int big = (g_ram[0xFC80 + i / 4] >> ((i % 4) * 2 + 1)) & 1, sz = big ? 16 : 8;
        if (o[0] < x0) x0 = o[0];
        if (o[0] + sz > x1) x1 = o[0] + sz;
        if (o[1] + sz > y1) y1 = o[1] + sz;
        if (np < MAP_PIECES) {
            cur[np].x = o[0]; cur[np].y = o[1]; cur[np].tile = o[2] & 0x1F;
            cur[np].flags = (uint8_t)((o[3] & 0xC0) | big);
            np++;
        }
    }
    if (x1 < 0) { MickeyCoopMapLatch(0, 0, 0, 0, 0, 0); return; }
    int mx = (x0 + x1) / 2, my = y1;
    for (int i = 0; i < np; i++) { cur[i].x -= mx; cur[i].y -= my; }
    static MapPiece hist[32][MAP_PIECES];
    static uint8_t hist_n[32];
    uint8_t idx = g_ram[MAP_IDX] & 31;
    if (!g_ram[MAP_ON]) {                    /* first frame: line up beside him */
        for (int i = 0; i < 32; i++) {
            g_ram[MAP_RING + i * 2] = (uint8_t)(mx - 14 > 0 ? mx - 14 : mx + 14);
            g_ram[MAP_RING + i * 2 + 1] = (uint8_t)my;
            memcpy(hist[i], cur, sizeof cur); hist_n[i] = (uint8_t)np;
        }
        g_ram[MAP_ON] = 1;
    }
    uint8_t lx = g_ram[MAP_RING + idx * 2], ly = g_ram[MAP_RING + idx * 2 + 1];
    int moving = lx != mx || ly != my;
    if (moving) {
        idx = (idx + 1) & 31;
        g_ram[MAP_RING + idx * 2] = (uint8_t)mx;
        g_ram[MAP_RING + idx * 2 + 1] = (uint8_t)my;
        g_ram[MAP_IDX] = idx;
    }
    memcpy(hist[idx], cur, sizeof cur); hist_n[idx] = (uint8_t)np;
    int k = (idx - TRAIL) & 31;
    /* Standing still she mirrors his pose; walking, the pose he had there. */
    if (!moving) { memcpy(hist[k], cur, sizeof cur); hist_n[k] = (uint8_t)np; }
    MickeyCoopMapPieces(hist_n[k], hist[k]);
    MickeyCoopMapLatch(1, g_ram[MAP_RING + k * 2], g_ram[MAP_RING + k * 2 + 1], 0, 0, g_ram[CO_PSTATE + 3] & 3);
}

/* Heart containers raise $02B0 (max hearts) of whoever touched them, and
 * each player has his own $02B0-$02B9. A container is for both: the one
 * behind gets the same max and the new hearts filled. Runs between frames,
 * so $02B0 is P1's and CO_PSTATE P2's. */
static void share_max_hearts(void)
{
    if (!g_ram[CO_ACTIVE] || !g_ram[CO_PINIT]) return;
    uint8_t *a = g_ram + PSTATE, *b = g_ram + CO_PSTATE;
    if (a[0] == b[0] || a[0] > 10 || b[0] > 10) return;
    uint8_t *lo = a[0] < b[0] ? a : b, *hi = lo == a ? b : a;
    unsigned add = (unsigned)(hi[0] - lo[0]);
    lo[0] = hi[0];
    if (lo[1]) lo[1] = (uint8_t)(lo[1] + add > lo[0] ? lo[0] : lo[1] + add);   /* not for one who is down */
    fprintf(stderr, "coop: max hearts shared (%d)\n", hi[0]);
}

/* Air meter: under water ($199E = 1) the player loses one unit of $199D a
 * frame (238 on diving in, $01:C6FC); at 0 he is hurt, it goes back to $40
 * and the game lets out its drowning bubble ($01:E0D9-$E13A). Not for the
 * magician, who breathes in a bubble, nor during an event ($1994). Shown as
 * the game's small bubbles, one per 30 frames left, under the lives block. P2's
 * $1950-$19AF are at CO_G2 + $10 between frames. */

static void air_frame(int two)
{
    static int off = -1;
    if (off < 0) { const char *e = getenv("MQ_AIR_HUD"); off = e && e[0] == '0'; }
    for (int p = 0; p < 2; p++) {
        int on = 0, x = 0, y = 0, n = 0, dir = 1, blink = 0;
        uint32_t blk = p ? CO_G2 + 0x10 - 0x1950 : 0;     /* + $19xx */
        int costume = p ? g_ram[CO_PSTATE + 3] & 3 : g_ram[COSTUME] & 3;
        int in_play = p ? two && g_ram[CO_ACTIVE] && alive(1) : !two || alive(0);
        if (!off && in_play && g_ram[blk + 0x199E] && !g_ram[blk + 0x1994] && costume != 1) {
            /* the player's hearts in the HUD buffer (rows 1-4): P1 left of
             * the coins, P2 right of them; one player: all of them */
            int c0 = 32, c1 = -1, r1 = -1;
            for (int r = 1; r <= 4; r++)
                for (int c = 0; c < 32; c++) {
                    uint16_t t = hud_rd(r, c) & 0x3FF;
                    if (t != 0x8E && t != 0x8F) continue;
                    if (two && (p ? c < 16 : c >= 16)) continue;
                    if (c < c0) c0 = c;
                    if (c > c1) c1 = c;
                    if (r > r1) r1 = r;
                }
            if (c1 >= 0) {
                int air = g_ram[blk + 0x199D];
                n = (air + AIR_STEP - 1) / AIR_STEP;
                if (n > 8) n = 8;
                blink = air < AIR_STEP;
                /* under the player's lives block (the bracketed frame, HUD
                 * rows 1-4), from its outer edge towards his hearts */
                int fc;
                if (!two) {                       /* stock 1P: the face at $206C */
                    fc = 18;
                    for (int c = 0; c < 31; c++) if ((hud_rd(1, c) & 0x3FF) == 0x06C) { fc = c; break; }
                    dir = 1;
                } else if (p) { fc = 19; dir = 1; }
                else if (s_hud_mirror) { fc = MickeyCoopHudP1Col() + 3; dir = -1; }
                else { fc = MickeyCoopHudP1Col(); dir = 1; }
                x = fc * 8; y = 5 * 8; on = n > 0;
            }
        }
        MickeyCoopAir(p, on, x, y, n, dir, blink);
    }
}

/* Column of P1's round frame in our HUD (row 1): 9 mirrored, 1 classic. */
int MickeyCoopHudP1Col(void) { return s_hud_mirror ? 9 : 1; }

void MickeyCoopHudFrame(void)
{
    if (!s_coop_on) return;
    if (!g_ram[0x0288]) {                    /* 1 PLAYER from the menu: stock game */
        MickeyCoopMapLatch(0, 0, 0, 0, 0, 0);
        MickeyCoopSkinHud(0, 0, 0, 0);
        s_split_view = 0;
        air_frame(0);
        return;
    }
    fix_turn();
    music_watch();
    map_frame();
    balloon_frame();
    /* stock 1P HUD, or the stock 2P one ("2P GAME" via the map: P1's block
     * in palette 3 at cols 0-7, P2's frame at col 19) */
    int stock = hud_rd(1, 18) == 0x206C ||
                (hud_rd(1, 1) == 0x2C64 && hud_rd(1, 19) == 0x2864);
    int ours = hud_rd(1, MickeyCoopHudP1Col()) == 0x2064 && hud_rd(1, 19) == 0x2864;
    s_in_level = stock || ours;
    split_frame();
    split_warn_frame();
    /* A lag frame can end inside P2's pass or an object's turn that sees her:
     * $02B0.., $0372 and the costume bytes are hers then, so the HUD built now
     * would show her hearts and lives in P1's block for a frame (a flash). The
     * HUD buffer and the skin/air latches stay as the last frame left them. */
    if (mid_pass()) return;
    if (!stock && !ours) { MickeyCoopSkinHud(0, 0, 0, 0); air_frame(1); return; }   /* no level HUD */
    share_max_hearts();
    int dirty = strip_bar();

    uint16_t g[4][32];
    for (int r = 0; r < 4; r++) for (int c = 0; c < 32; c++) g[r][c] = BLANK;

    int p1_worn = g_ram[COSTUME] & 3, p1 = p1_worn, p1_grey = 0;
    int pick = p1_pick();
    if (pick >= 0 && pick != p1_worn) { p1 = pick; p1_grey = 1; }
    if (g_ram[COSTUME + 1] != g_ram[COSTUME]) p1_grey = 1;        /* transforming */
    if (s_hud_mirror) {                      /* P1 mirrored: frame by the coins, hearts and gauge to the left */
        put_icon(g, 9, p1, p1_grey, 0, 0x0000);
        put_hearts(g, 8, g_ram[PSTATE + 0], g_ram[PSTATE + 1], -1);
        put_lives(g, 10, 0x2000, g_ram[0x0372]);
        put_gauge(g, 8, g_ram[COSTUME + 1] & 3, g_ram + PSTATE, -1);
    } else {
        put_icon(g, 1, p1, p1_grey, 0, 0x0000);
        put_hearts(g, 5, g_ram[PSTATE + 0], g_ram[PSTATE + 1], 1);
        put_lives(g, 2, 0x2000, g_ram[0x0372]);
        put_gauge(g, 5, g_ram[COSTUME + 1] & 3, g_ram + PSTATE, 1);
    }

    put_coins(g);

    const uint8_t *st2 = g_ram + CO_PSTATE;
    int p2 = st2[3] & 3;
    int p2_grey = st2[4] != st2[3];
    if (g_ram[CO_PICK2] && ((g_ram[CO_PICK2] - 1) & 3) != p2) { p2 = (g_ram[CO_PICK2] - 1) & 3; p2_grey = 1; }
    int face = MickeyCoopSkinActive() && (p2 == 0 || MickeyCoopSkinFaceSheet());
    put_icon(g, 19, p2, p2_grey, face, 0x0800);   /* pink, like her lives */
    put_hearts(g, 23, st2[0], st2[1], 1);
    put_lives(g, 20, 0x2800, g_ram[CO_ACTIVE] || g_ram[CO_PINIT] ? g_ram[CO_LIVES2] : g_ram[0x0372]);
    put_gauge(g, 23, st2[4] & 3, st2, 1);

    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 32; c++) dirty |= hud_wr(r + 1, c, g[r][c]);
    if (dirty) { g_ram[0x03F0]++; g_ram[0x03F1]++; }
    MickeyCoopSkinHud(1, face ? p2 + 1 : 0, 20 * 8, p2_grey);
    air_frame(1);
}
