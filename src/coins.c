/* Uncapped coins. The game keeps coins as three decimal digits at
 * $02A8-$02AA (hundreds, tens, ones) and stops at 999. This adds a high part
 * (thousands, 0-99) at $7F:EEF0, so the count goes to 99,999, and draws it in
 * the two free HUD cells left of the coin digits.
 *
 * Coin code (all bank 02 unless noted, found by the 999 compares):
 *   $02:FD1D  add 1 (JSL entry; SEP #$20 then the 999 check at $FD1F)
 *   $01:AF2E  add the constant bonus at $01:BCDA (3 digits), 999 check at $AF32
 *   $02:FD07  carry = coins >= price ($1A/$1B/$1C hundreds/tens/ones), RTL $FD1C
 *   $02:FD8B  coins -= price, RTL $FDBB
 *   $02:FD67  coins -= 1, RTL $FD8A
 *   $01:FACE  HUD: draws the digits to the BG buffer $7E:D8D4/D6/D8 when $037B
 *             is set ($2800+digit, $2820 blank, $0020 empty); $7E:D8D0/D2 are free cells.
 *   $02:CFE2  new game: coins = 0.  $01:8DFE: alternating-2P player swap.
 * Each hook does the whole operation in C and redirects to the routine's
 * exit, so the stock code only runs when the high part is not involved.
 *
 * Switch: MQ_COIN_LIMIT=0 (or co-op on with MQ_COIN_LIMIT unset). */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "common_rtl.h"
#include "snes/interp_bridge.h"

#define COINS      0x02A8u
#define HIGH       0x1EEF0u            /* $7F:EEF0 thousands, 0-99 (coop.c CO_BASE + $F0) */
#define HIGH_OTHER 0x1EEF1u            /* the other player's, alternating 2P */
#define HUD_COIN   0xD8D0u             /* $7E:D8D0, 5 cells of 2 bytes */
#define MAX_HIGH   99
#define STUB_SEC   0x06E190u           /* SEP #$20 : SEC : RTL */

static uint8_t s_bonus[3];
static int s_uncapped;
int MickeyCoinsUncapped(void) { return s_uncapped; }

static int32_t get_total(void)
{
    return g_ram[HIGH] * 1000 + g_ram[COINS] * 100 + g_ram[COINS + 1] * 10 + g_ram[COINS + 2];
}

static void set_total(int32_t v)
{
    if (v < 0) v = 0;
    if (v > MAX_HIGH * 1000 + 999) v = MAX_HIGH * 1000 + 999;
    g_ram[HIGH] = (uint8_t)(v / 1000);
    g_ram[COINS] = (uint8_t)(v / 100 % 10);
    g_ram[COINS + 1] = (uint8_t)(v / 10 % 10);
    g_ram[COINS + 2] = (uint8_t)(v % 10);
}

int32_t MickeyCoinsGet(void) { return get_total(); }
void MickeyCoinsSet(int32_t v) { set_total(v); }

static int32_t price(void) { return g_ram[0x1A] * 100 + g_ram[0x1B] * 10 + g_ram[0x1C]; }

static void on_add1(CpuState *cpu, uint32_t pc)
{
    (void)cpu; (void)pc;
    set_total(get_total() + 1);
    interp_bridge_pre_opcode_redirect(0x02FD5Du);      /* INC $037B, sound, RTL */
}

static void on_add_bonus(CpuState *cpu, uint32_t pc)
{
    (void)cpu; (void)pc;
    set_total(get_total() + s_bonus[0] * 100 + s_bonus[1] * 10 + s_bonus[2]);
    interp_bridge_pre_opcode_redirect(0x01AF5Du);
}

static void on_compare(CpuState *cpu, uint32_t pc)
{
    (void)cpu; (void)pc;
    if (g_ram[HIGH]) interp_bridge_pre_opcode_redirect(STUB_SEC);   /* enough */
}

static void on_sub(CpuState *cpu, uint32_t pc)
{
    (void)cpu; (void)pc;
    int32_t v = get_total() - price();
    if (v < 0) return;                                  /* stock behaviour */
    set_total(v);
    interp_bridge_pre_opcode_redirect(0x02FDB8u);       /* INC $037B : RTL */
}

static void on_sub1(CpuState *cpu, uint32_t pc)
{
    (void)cpu; (void)pc;
    int32_t v = get_total() - 1;
    if (v < 0) return;
    set_total(v);
    interp_bridge_pre_opcode_redirect(0x02FD87u);
}

static void wr16(uint32_t a, uint16_t v) { g_ram[a] = (uint8_t)v; g_ram[a + 1] = (uint8_t)(v >> 8); }

/* After the stock digits are written: add the high part and un-blank the
 * hundreds/tens when it is non-zero. */
static void on_hud(CpuState *cpu, uint32_t pc)
{
    (void)cpu; (void)pc;
    uint8_t h = g_ram[HIGH];
    if (!h) { wr16(HUD_COIN, 0x0020); wr16(HUD_COIN + 2, 0x0020); return; }
    wr16(HUD_COIN, h >= 10 ? (uint16_t)(0x2800 + h / 10) : 0x0020);
    wr16(HUD_COIN + 2, (uint16_t)(0x2800 + h % 10));
    wr16(HUD_COIN + 4, (uint16_t)(0x2800 + g_ram[COINS]));
    wr16(HUD_COIN + 6, (uint16_t)(0x2800 + g_ram[COINS + 1]));
}

static void on_new_game(CpuState *cpu, uint32_t pc) { (void)cpu; (void)pc; g_ram[HIGH] = 0; g_ram[HIGH_OTHER] = 0; }

static void on_player_swap(CpuState *cpu, uint32_t pc)
{
    (void)cpu; (void)pc;
    uint8_t t = g_ram[HIGH]; g_ram[HIGH] = g_ram[HIGH_OTHER]; g_ram[HIGH_OTHER] = t;
}

int MickeyCoopEnabled(void);   /* src/coop.c; its OnRomLoaded runs first */

void MickeyCoinsOnRomLoaded(uint8_t *rom, size_t size)
{
    const char *lim = getenv("MQ_COIN_LIMIT");
    int on = lim ? lim[0] == '0' : MickeyCoopEnabled();
    if (!on || size < 0x40000) return;

    /* Check the code we hook is what we expect (USA Rev 1). */
    static const struct { uint32_t off; uint8_t b[3]; } chk[] = {
        { 0x02 * 0x8000 + 0x7D1F, { 0xAD, 0xA8, 0x02 } },
        { 0x01 * 0x8000 + 0x2F2E, { 0xA2, 0x02, 0x18 } },
        { 0x02 * 0x8000 + 0x7D07, { 0xE2, 0x20, 0xAD } },
        { 0x02 * 0x8000 + 0x7D8B, { 0x38, 0xAD, 0xAA } },
        { 0x02 * 0x8000 + 0x7D67, { 0xE2, 0x20, 0xCE } },
        { 0x01 * 0x8000 + 0x7B1D, { 0xEE, 0xF0, 0x03 } },
    };
    for (size_t i = 0; i < sizeof chk / sizeof chk[0]; i++)
        if (memcmp(rom + chk[i].off, chk[i].b, 3) != 0) { fprintf(stderr, "coins: unexpected ROM, limit kept\n"); return; }
    const size_t stub_at = 0x06 * 0x8000 + (0xE190 - 0x8000);
    for (int i = 0; i < 4; i++)
        if (rom[stub_at + i] != 0xFF) { fprintf(stderr, "coins: stub space in use\n"); return; }
    static const uint8_t stub[] = { 0xE2, 0x20, 0x38, 0x6B };   /* SEP #$20 : SEC : RTL */
    memcpy(rom + stub_at, stub, sizeof stub);
    memcpy(s_bonus, rom + 0x01 * 0x8000 + (0xBCDA - 0x8000), 3);

    interp_bridge_add_pre_opcode_hook(0x02FD1Fu, on_add1);
    interp_bridge_add_pre_opcode_hook(0x01AF2Eu, on_add_bonus);
    interp_bridge_add_pre_opcode_hook(0x02FD07u, on_compare);
    interp_bridge_add_pre_opcode_hook(0x02FD8Bu, on_sub);
    interp_bridge_add_pre_opcode_hook(0x02FD69u, on_sub1);
    interp_bridge_add_pre_opcode_hook(0x01FB1Du, on_hud);
    interp_bridge_add_pre_opcode_hook(0x02CFE2u, on_new_game);
    interp_bridge_add_pre_opcode_hook(0x018DFEu, on_player_swap);
    s_uncapped = 1;
    fprintf(stderr, "coins: limit removed (max %d)\n", MAX_HIGH * 1000 + 999);
}
