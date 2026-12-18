/* Game-specific RAM variable declarations for Magical Quest Starring Mickey Mouse, The.
 *
 * The framework includes this by name (snes/cpu.c), so every project must
 * provide one even when it is empty. Populate it as WRAM locations are
 * identified, so generated code and hand-written host code refer to the same
 * address by the same name.
 *
 * Addresses are WRAM offsets (bank $7E). Evidence and the code that uses
 * each one: docs/COOP_RE_NOTES.md.
 */

#ifndef VARIABLES_H
#define VARIABLES_H

#include "types.h"

/* ── controllers ($01:BBE4 reads both pads every frame) ─────────────── */
#define MQ_PAD1_HELD        0x02C8  /* word */
#define MQ_PAD2_HELD        0x02CA  /* word */
#define MQ_PAD1_PRESSED     0x02CC  /* word, new this frame */
#define MQ_PAD2_PRESSED     0x02CE  /* word */
#define MQ_ACTIVE_PAD       0x0289  /* 0/1: which pad drives gameplay */
#define MQ_IN_HELD          0x02D0  /* word: active pad held ($01:BC01) */
#define MQ_IN_PRESSED       0x02D2  /* word: active pad pressed */
#define MQ_IN_ACT_HELD      0x02D4  /* 3 bytes: action flags, masks $02A2/$02A4/$02A6 */
#define MQ_IN_ACT_PRESSED   0x02D7  /* 3 bytes */
#define MQ_BTN_MASK_A       0x02A2  /* word: button mask for action 1 */
#define MQ_BTN_MASK_B       0x02A4
#define MQ_BTN_MASK_C       0x02A6

/* ── game mode ────────────────────────────────────────────────────────── */
#define MQ_TWO_PLAYER       0x0288  /* 1 = alternating 2P game */
#define MQ_DEMO_MODE        0x028A  /* 2 = attract demo playback */
#define MQ_DEMO_INDEX       0x0298

/* ── per-player state (swapped by $01:8DFE on turn change) ──────────── */
#define MQ_PSTATE_A         0x02A8  /* 32 bytes <-> $7EC400 */
#define MQ_PSTATE_B         0x0362  /* 22 bytes <-> $7EC480 */
#define MQ_WORLD            0x02AB  /* 0-based */
#define MQ_AREA             0x02AC  /* 0-based */
#define MQ_HEARTS           0x02B0  /* max hearts (PAR 7E02B00A) */
#define MQ_ENERGY           0x02B1
#define MQ_MAGIC            0x02B7
#define MQ_WATER            0x02B9
#define MQ_COSTUME          0x02B3  /* 0 normal, 1-3 outfits */
#define MQ_COSTUME_OWNED    0x02C0  /* 4 bytes */
#define MQ_LIVES            0x0372

/* ── level clock ($01:88B8) ───────────────────────────────────────────── */
#define MQ_TIME_DIGITS      0x035D  /* 3 bytes: hundreds, tens, ones */
#define MQ_TIME_SUBCOUNT    0x0360  /* reload $40, one second at 0 */

/* ── task scheduler ($01:BACA) ────────────────────────────────────────── */
#define MQ_TASK_BASE        0x0056  /* slots of $18 bytes: +0 state, +2 SP, +6 id */
#define MQ_TASK_STRIDE      0x18
#define MQ_TASK_COUNT       0x027F
#define MQ_NMI_FLAG         0x0281


/* ── object table ($03:9100 runs it each frame, from $01:84E4) ───────── */
#define MQ_OBJ_BASE         0x0490  /* slot 0 = Mickey; D register = slot base */
#define MQ_OBJ_SIZE         0x50    /* 10 slots, $0490-$07AF */
#define MQ_OBJ_STATE        0x00    /* +0 byte: 0 empty, 1 running coroutine */
#define MQ_OBJ_RESUME       0x02    /* +2..+5: saved P/PC/PB, resumed with RTI; BRK #0 = yield */
#define MQ_OBJ_TYPE         0x06    /* +6: type, dispatch table $03:87BA / $03:88BA */
#define MQ_PLAYER_XSUB      0x049B  /* X fraction */
#define MQ_PLAYER_X         0x049C  /* word, level pixels */
#define MQ_PLAYER_YSUB      0x049E
#define MQ_PLAYER_Y         0x049F  /* word, level pixels */
#define MQ_PLAYER_VY        0x04AE  /* word, signed: +5 falling, -3 rising */
#define MQ_OBJLOOP_COUNT    0x0286  /* slots left in this pass ($20 at entry) */
#define MQ_OBJLOOP_INDEX    0x0287  /* current slot index */
#define MQ_CAM_TARGET_X     0x17F0  /* word, follows player X */
#define MQ_CAM_TARGET_Y     0x17F2
#define MQ_OAM_COUNT        0x0408  /* sprite buffer fill */

#endif /* VARIABLES_H */
