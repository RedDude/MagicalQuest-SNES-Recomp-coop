/* Cheat / debug menu (the ' key; was F10).
 *
 * ' (no modifier) opens a panel over the game; Up/Down pick a row, Left/Right
 * pick the P1 / P2 column, Return or Space toggles, ' or Esc closes. While it
 * is open the level frame ($01:8487 JSR $84D7 .. $01:8493) is skipped, which
 * freezes every object and the clock; the sprite buffer of the last frame stays
 * up, so the scene is still drawn behind the panel.
 *
 * Cheats are plain RAM writes made once per frame, before the frame runs:
 *   invincible  hearts refilled, $033F = $BD and the record's "invincible" bit
 *               ($0490+8 bit 4) held, as the stock hit code leaves them
 *   lives       $0372 (P1) / the co-op life pool slot of P2 held at 99
 *   power       magic $02B7 and water $02B9 topped up to $20 (a full bar)
 *   costumes    $02C1-$02C3 = 1 (ownership is shared by both players)
 *   coins       $02A8-$02AA = 9,9,9 (shared)
 *   same input  P2 reads P1's pad (coop.c select_pad2), global
 *   colisao     debug view of tile / body collision (src/debug_collision.c)
 *   spawns      debug view of the level's object list: enemies / scene triggers (same file)
 *   camera      debug view of camera bounds, rooms and P2's camera (same file)
 *
 * Level row (FASE): Left/Right walk every world/area pair, Return warps. The
 * warp runs at the top of the level frame ($01:8487, task 0): world $02AB,
 * area $02AC, entry door $0373 = 0 and the stage id $02AD (the level start
 * does not recompute it: $01:819E, $02AD = $00:B79E[$00:B79E[world] + area]),
 * then the game's own 1P restart, JML $01:9547 with A = $D4 (-> $01:8145:
 * status refill, then the level start $01:8345). No life is taken.
 *
 * Load slot 10 of the host moved to Ctrl+F10 (config.ini) so F10 is free.
 *
 * Dev aids: MQ_CHEATS=<hex flags> turns cheats on at boot (see bit layout in
 * flag_bit), MQ_CHEATS_MENU=<frame> opens the panel at that frame (headless screenshots),
 * MQ_CHEATS_WARP=<frame>:<index> warps to level <index> of the FASE list.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "common_rtl.h"
#include "cpu_state.h"
#include "snes/interp_bridge.h"
#include "snes_overlay_draw.h"

#define SDL_MAIN_HANDLED 1
#include "desktop/sdl_compat.h"

extern int g_mickey_mirror_input;                 /* src/coop.c */
extern int g_mickey_swap_input;                   /* src/coop.c */
uint8_t *MickeyCoopP2State(void);
uint8_t *MickeyCoopP2Lives(void);
uint8_t *MickeyCoopP2Record(void);
uint8_t *MickeyCoopP2HurtTimer(void);

enum { R_INVINCIBLE, R_LIVES, R_POWER, R_COSTUMES, R_COINS, R_SAMEINPUT, R_SWAPINPUT, R_COLTILES, R_COLBODIES, R_CAMERA, R_SPAWNS, R_TRIGGERS, R_LEVEL, R_COUNT };
/* shared rows have one switch, per-player rows have one per player */
static const struct { const char *label; int per_player; } kRows[R_COUNT] = {
    [R_INVINCIBLE] = { "INVINCIBLE",         1 },
    [R_LIVES]      = { "INFINITE LIVES",   1 },
    [R_POWER]      = { "INFINITE POWER",    1 },
    [R_COSTUMES]   = { "ALL COSTUMES",      0 },
    [R_COINS]      = { "INFINITE COINS",   0 },
    [R_SAMEINPUT]  = { "P2 COPIES P1 INPUT", 0 },
    [R_SWAPINPUT]  = { "SWAP CONTROLS", 0 },
    [R_COLTILES]   = { "TILE COLLISION",      0 },
    [R_COLBODIES]  = { "BODY COLLISION", 0 },
    [R_CAMERA]     = { "CAMERA BOUNDS",  0 },
    [R_SPAWNS]     = { "ENEMY SPAWNS",   0 },
    [R_TRIGGERS]   = { "SCENE TRIGGERS", 0 },
    [R_LEVEL]      = { "LEVEL",              0 },
};

/* world/area pairs from the ROM table at $00:B79E (filled at ROM load) */
#define MAX_LEVELS 64
static struct { uint8_t world, area, stage; } s_levels[MAX_LEVELS];
static int s_nlevels, s_level, s_warp = -1;

static int s_open, s_row, s_col;
static unsigned s_frame;                       /* simulated frames since boot (or the last reset) */
static int s_fc_on;                            /* frame counter on screen */
static uint32_t s_flags;                       /* bit (row*2 + player) */
static int flag_bit(int row, int p) { return row * 2 + (kRows[row].per_player ? p : 0); }
static int is_on(int row, int p) { return (s_flags >> flag_bit(row, p)) & 1; }
static int any_on(int row) { return is_on(row, 0) | is_on(row, 1); }

/* ---- keyboard (edge detected; polled once per simulated frame) ---------- */

void MickeyCoopRequestBalloon(int p);              /* src/coop.c */
void MickeyCoopRequestPosSwap(void);
static SDL_Scancode s_l2[2] = { SDL_SCANCODE_UNKNOWN, SDL_SCANCODE_UNKNOWN };

/* Reads l2 from [player1]/[player2] of keybinds.ini (next to the exe). */
static void load_l2(void)
{
    FILE *f = fopen("keybinds.ini", "r");
    if (!f) return;
    char line[256];
    int p = -1;
    while (fgets(line, sizeof line, f)) {
        char *s = line;
        while (*s == ' ' || *s == '\t') s++;
        if (*s == '[') { p = !strncmp(s, "[player1]", 9) ? 0 : !strncmp(s, "[player2]", 9) ? 1 : -1; continue; }
        if (p < 0 || strncmp(s, "l2", 2) || (s[2] != ' ' && s[2] != '\t' && s[2] != '=')) continue;
        char *v = strchr(s, '=');
        if (!v) continue;
        v++;
        while (*v == ' ' || *v == '\t') v++;
        char *e = v + strlen(v);
        while (e > v && (e[-1] == '\n' || e[-1] == '\r' || e[-1] == ' ' || e[-1] == '\t')) *--e = 0;
        if (*v && strcmp(v, "None")) s_l2[p] = SDL_GetScancodeFromName(v);
    }
    fclose(f);
}

static int key_down(int scancode)
{
    int n = 0;
    const uint8_t *k = (const uint8_t *)SDL_GetKeyboardState(&n);
    return k && scancode < n && k[scancode];
}
static int edge(int scancode, uint8_t *prev)
{
    int d = key_down(scancode), e = d && !*prev;
    *prev = (uint8_t)d;
    return e;
}

/* Down state of the key that types ' on the active layout, wherever it is. */
static int quote_down(void)
{
    int n = 0;
    const uint8_t *k = (const uint8_t *)SDL_GetKeyboardState(&n);
    if (!k) return 0;
    for (int sc = 0; sc < n; sc++) {
        if (!k[sc]) continue;
#if SDL_MAJOR_VERSION >= 3
        if (SDL_GetKeyFromScancode((SDL_Scancode)sc, 0, false) == '\'') return 1;
#else
        if (SDL_GetKeyFromScancode((SDL_Scancode)sc) == '\'') return 1;
#endif
    }
    return key_down(SDL_SCANCODE_APOSTROPHE) | key_down(SDL_SCANCODE_GRAVE);
}

static void poll_keys(void)
{
    static uint8_t pI, pU, pF10, pF10b, pEsc, pUp, pDn, pLt, pRt, pRet, pSp;
    int shiftctrl = key_down(SDL_SCANCODE_LSHIFT) | key_down(SDL_SCANCODE_RSHIFT)
                  | key_down(SDL_SCANCODE_LCTRL) | key_down(SDL_SCANCODE_RCTRL);
    /* ' key: US layout = APOSTROPHE, ABNT2 = the key left of 1 (US grave position) */
    int q = quote_down(), f10 = q && !pF10 && !shiftctrl;
    pF10 = (uint8_t)q; (void)pF10b;
    int esc = edge(SDL_SCANCODE_ESCAPE, &pEsc);
    int up = edge(SDL_SCANCODE_UP, &pUp), dn = edge(SDL_SCANCODE_DOWN, &pDn);
    int lt = edge(SDL_SCANCODE_LEFT, &pLt), rt = edge(SDL_SCANCODE_RIGHT, &pRt);
    int ok = edge(SDL_SCANCODE_RETURN, &pRet) | edge(SDL_SCANCODE_SPACE, &pSp);

    {   /* N: frame counter on/off; Shift+N: back to 0 */
        static uint8_t pN;
        if (edge(SDL_SCANCODE_N, &pN) && !s_open) {
            if (key_down(SDL_SCANCODE_LSHIFT) | key_down(SDL_SCANCODE_RSHIFT)) { s_frame = 0; s_fc_on = 1; }
            else if (!shiftctrl) s_fc_on = !s_fc_on;
        }
    }
    if (edge(SDL_SCANCODE_U, &pU) && !shiftctrl && !s_open) s_flags ^= 1u << flag_bit(R_SWAPINPUT, 0);
    if (edge(SDL_SCANCODE_I, &pI) && !shiftctrl && !s_open) MickeyCoopRequestPosSwap();
    {   /* l2 of [player1] / [player2] in keybinds.ini (the SNES has no L2): balloon */
        static uint8_t pL2[2];
        for (int p = 0; p < 2; p++)
            if (s_l2[p] != SDL_SCANCODE_UNKNOWN && edge(s_l2[p], &pL2[p]) && !s_open) MickeyCoopRequestBalloon(p);
    }
    if (f10) { s_open = !s_open; return; }
    if (!s_open) return;
    if (esc) { s_open = 0; return; }
    if (up) s_row = (s_row + R_COUNT - 1) % R_COUNT;
    if (dn) s_row = (s_row + 1) % R_COUNT;
    if (s_row == R_LEVEL) {
        if (s_nlevels && lt) s_level = (s_level + s_nlevels - 1) % s_nlevels;
        if (s_nlevels && rt) s_level = (s_level + 1) % s_nlevels;
        if (s_nlevels && ok) { s_warp = s_level; s_open = 0; }
        return;
    }
    if (lt) s_col = 0;
    if (rt) s_col = 1;
    if (ok) s_flags ^= 1u << flag_bit(s_row, s_col);
}

/* ---- cheats ------------------------------------------------------------- */

#define REC_FLAGS   0x0498u        /* $0490 + 8: bit 4 = invincible */
#define HURT_TIMER  0x033Fu

static void apply_player(int p, uint8_t *st, uint8_t *lives, uint8_t *rec, uint8_t *hurt)
{
    if (is_on(R_INVINCIBLE, p)) {
        if (st && st[0] > 0 && st[1] < st[0]) st[1] = st[0];      /* hearts full */
        if (rec && hurt && st && st[1] > 0) { rec[8] |= 0x10; *hurt = 0xBD; }
    }
    if (is_on(R_LIVES, p) && lives && *lives < 99) *lives = 99;
    if (is_on(R_POWER, p) && st) {                      /* full bars are $20 (magic $02B7, water $02B9) */
        if (st[7] < 0x20) st[7] = 0x20;
        if (st[9] < 0x20) st[9] = 0x20;
    }
}

static int s_open_at = -1;
static int s_warp_at = -1, s_warp_idx;      /* MQ_CHEATS_WARP=<frame>:<index> */

/* The costume bar state, as the level start builds it ($01:F560) from the
 * owned costumes: $0336 = highest owned, $0335 = next index to check, the bar
 * order in $032E/$032F (worn first, then the others in $00:ED26 order), the
 * $ED2A mask, no pick ($0332), and $0337 = $FF to redraw the bar ($01:F7C6).
 * Just setting $02C1-$02C3 made the selector ($01:F674) take them as three
 * new costumes one a frame: it equipped one and left the bar order and the
 * pick mixed up (wrong icons, picking climber put on the magician). */
static uint16_t s_ed2a[4];
static void costume_bar_init(void)
{
    int top = 3;
    while (top > 0 && !g_ram[0x02C0 + top]) top--;
    g_ram[0x0336] = (uint8_t)top;
    g_ram[0x0335] = (uint8_t)(top + 1);
    uint8_t o[4] = { 0 };
    o[0] = g_ram[0x02B3] & 3;
    for (int x = 3, y = 3; x >= 0; x--) if (x != o[0]) o[y--] = (uint8_t)x;
    uint16_t w = (uint16_t)((o[1] << 4 | o[0]) | (o[3] << 4 | o[2]) << 8);
    g_ram[0x0330] = 0xB7; g_ram[0x0331] = 0xBB;
    w = (uint16_t)((w | s_ed2a[top]) & 0xBBB7);
    g_ram[0x032E] = (uint8_t)w; g_ram[0x032F] = (uint8_t)(w >> 8);
    g_ram[0x0332] = 0;
    g_ram[0x0333] = 0;
    g_ram[0x0337] = 0xFF;
}      /* MQ_CHEATS_MENU=<frame>: open the panel at that frame */

void MickeyCheatsBeforeFrame(void)
{
    static int frame;
    if (!frame) load_l2();
    ++frame;
    ++s_frame;
    if (s_open_at >= 0 && frame == s_open_at) s_open = 1;
    if (s_warp_at >= 0 && frame >= s_warp_at && s_nlevels) { s_warp = s_warp_idx % s_nlevels; s_warp_at = -1; }
    poll_keys();
    g_mickey_mirror_input = is_on(R_SAMEINPUT, 0);
    g_mickey_swap_input = is_on(R_SWAPINPUT, 0);
    if (!s_flags) return;

    apply_player(0, g_ram + 0x02B0, g_ram + 0x0372, g_ram + REC_FLAGS - 8, g_ram + HURT_TIMER);
    uint8_t *st2 = MickeyCoopP2State();
    if (st2) apply_player(1, st2, MickeyCoopP2Lives(), MickeyCoopP2Record(), MickeyCoopP2HurtTimer());

    if (any_on(R_COSTUMES) && !(g_ram[0x02C1] && g_ram[0x02C2] && g_ram[0x02C3])) {
        g_ram[0x02C1] = g_ram[0x02C2] = g_ram[0x02C3] = 1;
        costume_bar_init();
    }
    if (any_on(R_COINS)) g_ram[0x02A8] = g_ram[0x02A9] = g_ram[0x02AA] = 9;
}

int MickeyCheatsOpen(void) { return s_open; }
void MickeyFrameCounterReset(void) { s_frame = 0; }   /* after a save state loads */
int MickeyFrameCounterOn(void) { return s_fc_on; }

/* collision view (src/debug_collision.c), not a cheat: no RAM writes */
void MickeyCollisionDraw(uint8_t *dst, size_t pitch, int fw, int fh, int tiles, int bodies);
void MickeyCameraDraw(uint8_t *dst, size_t pitch, int fw, int fh);
void MickeySpawnDraw(uint8_t *dst, size_t pitch, int fw, int fh, int enemies, int triggers);
int MickeyCollisionViewOn(void) { return any_on(R_COLTILES) | any_on(R_COLBODIES) | any_on(R_CAMERA) | any_on(R_SPAWNS) | any_on(R_TRIGGERS); }
void MickeyCollisionViewDraw(uint8_t *dst, size_t pitch, int fw, int fh)
{
    MickeyCollisionDraw(dst, pitch, fw, fh, any_on(R_COLTILES), any_on(R_COLBODIES));
    MickeySpawnDraw(dst, pitch, fw, fh, any_on(R_SPAWNS), any_on(R_TRIGGERS));
    if (any_on(R_CAMERA)) MickeyCameraDraw(dst, pitch, fw, fh);
}

/* $01:8487 JSR $84D7 (the level frame) .. $01:8496: skip it while open. */
static void on_level_frame(CpuState *c, uint32_t pc)
{
    (void)pc;
    if (s_warp >= 0) {
        int i = s_warp; s_warp = -1;
        g_ram[0x02AB] = s_levels[i].world;
        g_ram[0x02AC] = s_levels[i].area;
        g_ram[0x02AD] = s_levels[i].stage;
        g_ram[0x0373] = 0;
        fprintf(stderr, "cheats: warp to world %d area %d (stage $%02X)\n",
                s_levels[i].world, s_levels[i].area, s_levels[i].stage);
        c->A = (uint16_t)((c->A & 0xFF00) | 0xD4);
        interp_bridge_pre_opcode_redirect(0x019547);
        return;
    }
    if (s_open) interp_bridge_pre_opcode_redirect(0x018496);
}

void MickeyCheatsOnRomLoaded(const uint8_t *rom, size_t size)
{
    const char *f = getenv("MQ_CHEATS");
    if (f && *f) s_flags = (uint32_t)strtoul(f, NULL, 16);
    if (size > 0x6D32)                              /* $00:ED2A */
        for (int i = 0; i < 4; i++) s_ed2a[i] = (uint16_t)(rom[0x6D2A + i * 2] | rom[0x6D2B + i * 2] << 8);
    /* $00:B79E: start index per world (7 bytes, rising), then stage ids */
    if (size > 0x379E + 0x40) {
        const uint8_t *t = rom + 0x379E;
        s_nlevels = 0;
        for (int w = 0; w < 7; w++) {
            int end = w < 6 ? t[w + 1] : 0x2C;     /* last world: up to the next table */
            for (int a = 0; t[w] + a < end && s_nlevels < MAX_LEVELS; a++) {
                s_levels[s_nlevels].world = (uint8_t)w;
                s_levels[s_nlevels].area = (uint8_t)a;
                s_levels[s_nlevels].stage = t[t[w] + a];
                s_nlevels++;
            }
        }
    }
    { const char *fc = getenv("MQ_FRAMES"); if (fc && *fc && *fc != '0') s_fc_on = 1; }
    const char *m = getenv("MQ_CHEATS_MENU");
    if (m && *m) s_open_at = atoi(m);
    const char *wv = getenv("MQ_CHEATS_WARP");
    if (wv && *wv && sscanf(wv, "%d:%d", &s_warp_at, &s_warp_idx) != 2) s_warp_at = -1;
    for (int i = 0; i < s_nlevels; i++)
        fprintf(stderr, "%s%d:%d-%d/$%02X", i ? " " : "cheats: levels ", i,
                s_levels[i].world + 1, s_levels[i].area + 1, s_levels[i].stage);
    if (s_nlevels) fprintf(stderr, "\n");

    static const uint8_t jsr[] = { 0x20, 0xD7, 0x84 }, next[] = { 0xAD, 0x7F, 0x03 };
    /* ($01:8487 is file offset 0x8487 in a LoROM image: bank 1, offset - $8000 + $8000) */
    if (size < 0x40000 || memcmp(rom + 0x8487, jsr, 3) != 0
        || memcmp(rom + 0x8496, next, 3) != 0) {
        fprintf(stderr, "cheats: unexpected code at $01:8487, menu will not freeze the game\n");
        return;
    }
    interp_bridge_add_pre_opcode_hook(0x018487u, on_level_frame);
}

/* ---- drawing ------------------------------------------------------------ */

#define COL_PANEL  0xFF14143Cu
#define COL_EDGE   0xFFE0E0FFu
#define COL_TEXT   0xFFFFFFFFu
#define COL_DIM    0xFF9090B0u
#define COL_SEL    0xFF3A3A8Cu
#define COL_ON     0xFF6BE06Bu

void MickeyCheatsDraw(uint8_t *dst, size_t pitch, int fw, int fh)
{
    uint32_t *px = (uint32_t *)dst;
    int stride = (int)(pitch / 4);
    (void)fw;
    if (s_fc_on) {
        char b[24];
        snprintf(b, sizeof b, "%u", s_frame);
        int w = (int)strlen(b) * 8 + 6;
        snes_ovl_fill_rect(px, stride, fh, 2, 2, w, 11, 0xC0000000u);
        snes_ovl_draw_text(px, stride, fh, 5, 4, b, 0xFFFFFF60u, 1);
    }
    if (!s_open) return;
    const int x0 = 8, y0 = 4, w = 240, h = 24 + R_COUNT * 11 + 18;
    snes_ovl_fill_rect(px, stride, fh, x0, y0, w, h, COL_PANEL);
    snes_ovl_stroke_rect(px, stride, fh, x0, y0, w, h, COL_EDGE);
    snes_ovl_draw_text(px, stride, fh, x0 + 8, y0 + 6, "CHEAT MENU", COL_TEXT, 1);
    const int c1 = x0 + w - 68, c2 = x0 + w - 32;
    snes_ovl_draw_text(px, stride, fh, c1, y0 + 6, "P1", COL_DIM, 1);
    snes_ovl_draw_text(px, stride, fh, c2, y0 + 6, "P2", COL_DIM, 1);
    for (int r = 0; r < R_COUNT; r++) {
        int y = y0 + 20 + r * 11;
        if (r == s_row) snes_ovl_fill_rect(px, stride, fh, x0 + 3, y - 1, w - 6, 10, COL_SEL);
        snes_ovl_draw_text(px, stride, fh, x0 + 8, y, kRows[r].label, COL_TEXT, 1);
        if (r == R_LEVEL) {
            char buf[32];
            if (s_nlevels)
                snprintf(buf, sizeof buf, "< %d-%d  $%02X >", s_levels[s_level].world + 1,
                         s_levels[s_level].area + 1, s_levels[s_level].stage);
            else snprintf(buf, sizeof buf, "-");
            snes_ovl_draw_text(px, stride, fh, x0 + 100, y, buf, r == s_row ? COL_ON : COL_DIM, 1);
            continue;
        }
        for (int p = 0; p < 2; p++) {
            if (!kRows[r].per_player && p == 1) continue;
            int on = is_on(r, p);
            int cx = p ? c2 : c1;
            snes_ovl_stroke_rect(px, stride, fh, cx + 4, y, 8, 8, COL_TEXT);
            if (on) snes_ovl_fill_rect(px, stride, fh, cx + 6, y + 2, 4, 4, COL_ON);
            if (r == s_row && (kRows[r].per_player ? p == s_col : 1))
                snes_ovl_stroke_rect(px, stride, fh, cx + 1, y - 1, 15, 10, COL_EDGE);
        }
    }
    snes_ovl_draw_text(px, stride, fh, x0 + 8, y0 + h - 14, s_row == R_LEVEL ? "</> PICK  ENTER GO" : "'/ESC CLOSE  ENTER TOGGLE", COL_DIM, 1);
}
