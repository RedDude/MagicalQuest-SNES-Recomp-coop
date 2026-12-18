/* F10 cheat menu.
 *
 * F10 (no modifier) opens a panel over the game; Up/Down pick a row, Left/Right
 * pick the P1 / P2 column, Return or Space toggles, F10 or Esc closes. While it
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
 *
 * Load slot 10 of the host moved to Ctrl+F10 (config.ini) so F10 is free.
 *
 * Dev aids: MQ_CHEATS=<hex flags> turns cheats on at boot (see bit layout in
 * flag_bit), MQ_CHEATS_MENU=<frame> opens the panel at that frame (headless screenshots).
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "common_rtl.h"
#include "snes/interp_bridge.h"
#include "snes_overlay_draw.h"

#define SDL_MAIN_HANDLED 1
#include "desktop/sdl_compat.h"

extern int g_mickey_mirror_input;                 /* src/coop.c */
uint8_t *MickeyCoopP2State(void);
uint8_t *MickeyCoopP2Lives(void);
uint8_t *MickeyCoopP2Record(void);
uint8_t *MickeyCoopP2HurtTimer(void);

enum { R_INVINCIBLE, R_LIVES, R_POWER, R_COSTUMES, R_COINS, R_SAMEINPUT, R_COUNT };
/* shared rows have one switch, per-player rows have one per player */
static const struct { const char *label; int per_player; } kRows[R_COUNT] = {
    [R_INVINCIBLE] = { "INVULNERAVEL",       1 },
    [R_LIVES]      = { "VIDAS INFINITAS",    1 },
    [R_POWER]      = { "PODER INFINITO",     1 },
    [R_COSTUMES]   = { "TODAS AS ROUPAS",    0 },
    [R_COINS]      = { "MOEDAS INFINITAS",   0 },
    [R_SAMEINPUT]  = { "P2 COPIA O INPUT P1", 0 },
};

static int s_open, s_row, s_col;
static uint32_t s_flags;                       /* bit (row*2 + player) */
static int flag_bit(int row, int p) { return row * 2 + (kRows[row].per_player ? p : 0); }
static int is_on(int row, int p) { return (s_flags >> flag_bit(row, p)) & 1; }
static int any_on(int row) { return is_on(row, 0) | is_on(row, 1); }

/* ---- keyboard (edge detected; polled once per simulated frame) ---------- */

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

static void poll_keys(void)
{
    static uint8_t pF10, pEsc, pUp, pDn, pLt, pRt, pRet, pSp;
    int shiftctrl = key_down(SDL_SCANCODE_LSHIFT) | key_down(SDL_SCANCODE_RSHIFT)
                  | key_down(SDL_SCANCODE_LCTRL) | key_down(SDL_SCANCODE_RCTRL);
    int f10 = edge(SDL_SCANCODE_F10, &pF10) && !shiftctrl;
    int esc = edge(SDL_SCANCODE_ESCAPE, &pEsc);
    int up = edge(SDL_SCANCODE_UP, &pUp), dn = edge(SDL_SCANCODE_DOWN, &pDn);
    int lt = edge(SDL_SCANCODE_LEFT, &pLt), rt = edge(SDL_SCANCODE_RIGHT, &pRt);
    int ok = edge(SDL_SCANCODE_RETURN, &pRet) | edge(SDL_SCANCODE_SPACE, &pSp);

    if (f10) { s_open = !s_open; return; }
    if (!s_open) return;
    if (esc) { s_open = 0; return; }
    if (up) s_row = (s_row + R_COUNT - 1) % R_COUNT;
    if (dn) s_row = (s_row + 1) % R_COUNT;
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
    if (s_open_at >= 0 && ++frame == s_open_at) s_open = 1;
    poll_keys();
    g_mickey_mirror_input = is_on(R_SAMEINPUT, 0);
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

/* $01:8487 JSR $84D7 (the level frame) .. $01:8496: skip it while open. */
static void on_level_frame(CpuState *c, uint32_t pc)
{
    (void)c; (void)pc;
    if (s_open) interp_bridge_pre_opcode_redirect(0x018496);
}

void MickeyCheatsOnRomLoaded(const uint8_t *rom, size_t size)
{
    const char *f = getenv("MQ_CHEATS");
    if (f && *f) s_flags = (uint32_t)strtoul(f, NULL, 16);
    if (size > 0x6D32)                              /* $00:ED2A */
        for (int i = 0; i < 4; i++) s_ed2a[i] = (uint16_t)(rom[0x6D2A + i * 2] | rom[0x6D2B + i * 2] << 8);
    const char *m = getenv("MQ_CHEATS_MENU");
    if (m && *m) s_open_at = atoi(m);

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
    if (!s_open) return;
    uint32_t *px = (uint32_t *)dst;
    int stride = (int)(pitch / 4);
    (void)fw;
    const int x0 = 8, y0 = 28, w = 240, h = 24 + R_COUNT * 14 + 22;
    snes_ovl_fill_rect(px, stride, fh, x0, y0, w, h, COL_PANEL);
    snes_ovl_stroke_rect(px, stride, fh, x0, y0, w, h, COL_EDGE);
    snes_ovl_draw_text(px, stride, fh, x0 + 8, y0 + 6, "MENU DE CHEATS", COL_TEXT, 1);
    const int c1 = x0 + w - 68, c2 = x0 + w - 32;
    snes_ovl_draw_text(px, stride, fh, c1, y0 + 6, "P1", COL_DIM, 1);
    snes_ovl_draw_text(px, stride, fh, c2, y0 + 6, "P2", COL_DIM, 1);
    for (int r = 0; r < R_COUNT; r++) {
        int y = y0 + 22 + r * 14;
        if (r == s_row) snes_ovl_fill_rect(px, stride, fh, x0 + 3, y - 2, w - 6, 12, COL_SEL);
        snes_ovl_draw_text(px, stride, fh, x0 + 8, y, kRows[r].label, COL_TEXT, 1);
        for (int p = 0; p < 2; p++) {
            if (!kRows[r].per_player && p == 1) continue;
            int on = is_on(r, p);
            int cx = p ? c2 : c1;
            snes_ovl_stroke_rect(px, stride, fh, cx + 4, y, 9, 9, COL_TEXT);
            if (on) snes_ovl_fill_rect(px, stride, fh, cx + 6, y + 2, 5, 5, COL_ON);
            if (r == s_row && (kRows[r].per_player ? p == s_col : 1))
                snes_ovl_stroke_rect(px, stride, fh, cx, y - 2, 17, 13, COL_EDGE);
        }
    }
    snes_ovl_draw_text(px, stride, fh, x0 + 8, y0 + h - 14, "F10/ESC FECHA  ENTER MARCA", COL_DIM, 1);
}
