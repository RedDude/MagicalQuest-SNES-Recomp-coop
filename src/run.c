/* Run button (mod "mq.run"). Hold X while walking to run.
 *
 * The game already has a run: on a downhill slope the player's speed (+$19,
 * 8.8, D = the player record) climbs past $0200, and $01:CE79 then picks the
 * run animation (anim 3 when speed >= $0200, 2 when >= $0154). On flat ground
 * $01:CF09 eases the speed toward Y = $0180 (LDY at $CF0B): it accelerates
 * with $01:A117 when below and decelerates with $01:A13F when above.
 *
 * This mod only changes that target: before CPY $19 at $01:CF0E, while X and
 * Left or Right are held, Y = RUN_SPEED (the slope's peak). Acceleration,
 * animation and the slow-down after X is released are all the game's own.
 *
 * Running jump: the air control ($01:D01A) caps +$19 at $195D = $0180, so a
 * jump drops to $0170-$0180 whatever the speed on the ground was. At the
 * start of the player's slot turn ($03:910F, D = $0490) the mod keeps the
 * last running ground speed (state $04/$08, X held, >= $0200) and, in the
 * air (states $0C rising, $0E falling, $10), puts it back into +$19 and
 * raises $195D to it for this turn only (restored at $03:9139, the end of
 * the turn), while X and the direction of the jump stay held. Letting go
 * hands the speed back to the game's air physics for the rest of the jump.
 * The height of the jump does not change.
 *
 * Per player: in co-op $7F:F8DB (coop.c CO_INP2) is 1 during P2's turn.
 *
 * Both players: gameplay reads the pad from $02D0, and in co-op src/coop.c
 * loads pad 2 there for P2's pass, so the same hook serves both.
 *
 * Switch: the "mq.run" mod package (on by default); MQ_RUN=0/1 overrides.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include "common_rtl.h"
#include "snes/interp_bridge.h"
#include "mod_runtime.h"

#define RUN_PKG    "mq.run"
#define TARGET_PC  0x01CF0Eu        /* CPY $19, Y = flat-ground target speed */
#define IN_HELD    0x02D0u          /* word: active pad held */
#define BTN_X      0x0040u
#define BTN_LR     0x0300u
#define RUN_SPEED  0x0220u          /* peak seen running down the 1-1 slope */
#define MOVE_PC    0x03910Fu        /* object loop, start of a slot turn (D = record) */
#define REC        0x0490u          /* player record (slot 0) */
#define IN_P2      0x1F8DBu         /* $7F:F8DB, src/coop.c CO_INP2: 1 in P2's pass */

#define END_PC     0x039139u        /* object loop, end of a slot turn */
#define AIR_CAP    0x195Du          /* word: speed cap of the air control, $01:D01A */

static uint16_t s_carry[2];         /* running speed taken into the jump, 0 = none */
static uint16_t s_cap_saved;        /* $195D before it was raised, 0 = not raised */

static uint16_t held_pad(void) { return g_ram[IN_HELD] | g_ram[IN_HELD + 1] << 8; }

static void on_move(CpuState *cpu, uint32_t pc)
{
    (void)pc;
    if (cpu->D != REC) return;
    int p = g_ram[IN_P2] & 1;
    uint16_t held = held_pad();
    uint8_t state = g_ram[REC + 0x2D];
    uint16_t spd = g_ram[REC + 0x19] | g_ram[REC + 0x1A] << 8;
    uint16_t dir_btn = g_ram[REC + 0x14] ? 0x0200 : 0x0100;      /* 0 = right */
    switch (state) {
    case 0x04: case 0x08:
        s_carry[p] = (held & BTN_X) && spd >= 0x0200 && g_ram[REC + 0x1B] == 0 ? spd : 0;
        break;
    case 0x0C: case 0x0E: case 0x10:
        if (!s_carry[p]) break;
        if (!(held & BTN_X) || !(held & dir_btn)) { s_carry[p] = 0; break; }
        g_ram[REC + 0x19] = (uint8_t)s_carry[p];
        g_ram[REC + 0x1A] = (uint8_t)(s_carry[p] >> 8);
        s_cap_saved = g_ram[AIR_CAP] | g_ram[AIR_CAP + 1] << 8;
        g_ram[AIR_CAP] = (uint8_t)s_carry[p];
        g_ram[AIR_CAP + 1] = (uint8_t)(s_carry[p] >> 8);
        break;
    default:
        s_carry[p] = 0;
    }
}

static void on_target(CpuState *cpu, uint32_t pc)
{
    (void)pc;
    uint16_t held = held_pad();
    if ((held & BTN_X) && (held & BTN_LR) && cpu->Y == 0x0180) cpu->Y = RUN_SPEED;
}

static void on_end(CpuState *cpu, uint32_t pc)
{
    (void)pc;
    if (cpu->D != REC || !s_cap_saved) return;
    g_ram[AIR_CAP] = (uint8_t)s_cap_saved;
    g_ram[AIR_CAP + 1] = (uint8_t)(s_cap_saved >> 8);
    s_cap_saved = 0;
}

static void run_activated(void) {}
SNES_MOD_CONSTRUCTOR(register_run_mod) { snes_mod_register_activation_plugin(RUN_PKG, run_activated); }

void MickeyRunOnRomLoaded(const uint8_t *rom, size_t size)
{
    const char *v = getenv("MQ_RUN");
    int on = v && *v ? v[0] == '1' : snes_mod_runtime_feature_enabled_c(RUN_PKG, "run");
    if (!on || size < 0x10000) return;
    static const uint8_t expect[] = { 0xA0, 0x80, 0x01, 0xC4, 0x19 };   /* LDY #$0180 : CPY $19 */
    const uint8_t *at = rom + 0x8000 + (0xCF0B - 0x8000);
    for (int i = 0; i < 5; i++)
        if (at[i] != expect[i]) { fprintf(stderr, "run: unexpected code at $01:CF0B\n"); return; }
    interp_bridge_add_pre_opcode_hook(TARGET_PC, on_target);
    interp_bridge_add_pre_opcode_hook(MOVE_PC, on_move);
    interp_bridge_add_pre_opcode_hook(END_PC, on_end);
    fprintf(stderr, "run: enabled (hold X)\n");
}
