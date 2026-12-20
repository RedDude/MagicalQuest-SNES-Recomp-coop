/* Simultaneous 2P co-op, prototype (stage 2 of docs/COOP_HANDOVER.md).
 *
 * The game's objects live at $0490 + n*$50 (10 slots) and are run each frame
 * by the object loop $03:9100, called from the level frame routine at
 * $01:84E4. Mickey is slot 0. His code is hard-wired to slot 0 (many absolute
 * $049C/$049F references), so P2 cannot simply be spawned in another slot.
 * Instead P2 has his own copy of the slot-0 record, and each frame the object
 * loop's slot 0 is run once more with that copy swapped in and pad 2 selected
 * (approach A in the handover, the same design as MegaManXSNESRecomp's co-op).
 *
 * ROM patch:
 *   $01:84E4  JSL $03:9100  ->  JSL $06:E170
 *   $06:E170  NOP              ; C hook: swap P2 record + pad 2 in
 *             JSL $06:E180     ; one pass of the object loop, slot 0 only
 *             NOP              ; C hook: swap back
 *             JML $03:9100     ; normal loop (P1 and all other objects)
 *   $06:E180  PHD : SEP #$20 : LDA #1 : STA $0286 : STZ $0287 : JML $03:9109
 *             (enters the loop after its own PHD/count setup; it ends in PLD/RTL)
 *
 * State lives in WRAM so snapshots and netplay carry it: $7F:F800.
 * Switch: the "mq.coop" mod package (mods/preloaded/packages/mq.coop), on by
 * default; MQ_COOP=0/1 overrides it for dev runs. MQ_COOP_TRACE=1 logs low-WRAM bytes the P2 pass
 * writes outside the record (globals that still need per-player handling). */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "common_rtl.h"
#include "snes/interp_bridge.h"
#include "mod_runtime.h"
#include "cpu_state.h"

/* ---- Free passes ---------------------------------------------------------
 * The extra passes co-op runs on the emulated CPU (P2's sprite build and
 * spawner pass for her split view, P2's own turn) cost SNES cycles that the
 * real game never had: past the field's budget the game lags every other
 * frame (30 fps, and slower with more objects). The split view's passes are
 * a host addition, like a second PPU, so their clocks are taken back: the
 * beam does not see them. MQ_COOP_CYC=1 prints what each pass cost. */
enum { FP_BUILD2, FP_SPAWN2, FP_P2, FP_N };
static uint64_t s_fp_t0[FP_N], s_fp_sum[FP_N];
/* Taking the clocks back at the end was not enough: the interpreter walks
 * the beam after every opcode and the beam driver's frame deadline
 * ($interp_bridge_set_master_deadline) ends the field in the middle of a
 * long pass, so the split view's passes still made every other frame a lag
 * frame (game logic at 30 fps). A free pass now holds the beam and lifts the
 * deadline; at its end the clocks are taken back and the deadline is put at
 * the beam's next V=225 again, as the driver sets it. */
#include "snes/snes.h"
#include "common_cpu_infra.h"
static int s_fp_free;                      /* a free pass is running (they don't nest) */
static void fp_begin_ex(int k, int free_pass)
{
    s_fp_t0[k] = g_cpu.master_cycles;
    if (free_pass && g_snes && !s_fp_free) {
        snes_sync_master_clock(g_snes, g_cpu.master_cycles);   /* pay what the beam is owed first */
        snes_beam_hold(1);
        interp_bridge_set_master_deadline(0);
        s_fp_free = k + 1;
    }
}
static void fp_begin(int k) { fp_begin_ex(k, k != FP_P2); }
static void fp_end(int k, int refund)
{
    uint64_t d = g_cpu.master_cycles > s_fp_t0[k] ? g_cpu.master_cycles - s_fp_t0[k] : 0;
    s_fp_sum[k] += d;
    if (refund && g_cpu.master_cycles >= d) g_cpu.master_cycles -= d;
    if (s_fp_free == k + 1) {
        s_fp_free = 0;
        snes_beam_hold(0);
        uint32_t to_vb = snes_master_clocks_until_line(g_snes, 225);
        interp_bridge_set_master_deadline(g_snes->beamMasterLast + (to_vb ? to_vb : 357368u));
    }
}
void MickeyCoopCycReport(void)
{
    static int on = -1;
    if (on < 0) { const char *v = getenv("MQ_COOP_CYC"); on = v && *v == '1'; }
    if (on) fprintf(stderr, "cyc f=%u build2=%llu spawn2=%llu p2=%llu (field %u)\n", snes_frame_counter,
                    (unsigned long long)s_fp_sum[0], (unsigned long long)s_fp_sum[1], (unsigned long long)s_fp_sum[2], 357368u);
    memset(s_fp_sum, 0, sizeof s_fp_sum);
}

#define REC        0x0490u
#define REC_LEN    0x50u
#define CO_BASE    0x1F800u            /* g_ram index of $7F:F800 */
#define CO_ACTIVE  (CO_BASE + 0x00)    /* 1 = P2 record valid */
#define CO_REC     (CO_BASE + 0x10)    /* P2 slot-0 record, $50 bytes */
#define CO_PAD     (CO_BASE + 0x60)    /* saved $02D0-$02D9 */
#define CO_TMP     (CO_BASE + 0x70)    /* swap scratch, $50 bytes */
#define CO_GFXQ    (CO_BASE + 0xC0)    /* saved $040F-$041F */
#define CO_PSTATE  (CO_BASE + 0xE0)    /* P2's $02B0-$02B9 (hearts, costume, magic, water) */
#define CO_PINIT   (CO_BASE + 0xEA)    /* 1 = CO_PSTATE holds P2's own values */
#define CO_LIVES2  (CO_BASE + 0xEB)    /* P2's lives ($0372 is P1's); $FF = game over */
#define CO_L2RESET (CO_BASE + 0xEC)    /* 1 = P2's lives restart from P1's (new game, continue) */
#define CO_HOLD2   (CO_BASE + 0xED)    /* 1 while P2's carried object is placed */
#define CO_FINAL2  (CO_BASE + 0xEE)
#define CO_GRACE   (CO_BASE + 0xAC)    /* frames left with no distance balloon (after a pop) */
#define CO_SOFT    (CO_BASE + 0xEF)    /* bit p = player p's balloon is a distance one: no life, no refill */
#define CO_EPAD    (CO_BASE + 0x78)    /* P1's $02D0-$02D9 while P2 has an object's turn */    /* 1 = P2 died last: the stock end takes her life */

/* Per-player status, swapped in for P2's pass so each player has his own:
 *   $02B0 max hearts, $02B1 hearts, $02B2/$02B3 previous/current costume,
 *   $02B4 costume the body shows (player code $01:E4DE transforms when it
 *   differs from $02B3), $02B5-$02B6 flags, $02B7/$02B8 magic, $02B9 water.
 * Costume ownership ($02C0-$02C3) and coins stay shared. */
#define PSTATE     0x02B0u
#define PSTATE_LEN 10u
#define COSTUME    0x02B3u
#define OWNED      0x02C0u

/* Player tile upload requests: P1's pass only writes them when his frame
 * changes, so P2's request would otherwise be uploaded over P1's tiles. */
#define GFXQ       0x040Fu
#define GFXQ_LEN   0x11u

#define CO_DRAWING (CO_BASE + 0x01)    /* 1 while P2's draw pass runs */
#define CO_OAM0    (CO_BASE + 0x02)    /* word: sprite buffer index before P2 */
#define OAM_BUF    0xFA80u             /* $7E:FA80, 4 bytes per sprite */

/* Player draw: $01:920A checks slot 0 and runs the object drawer $01:9289
 * with D=$0490, then $01:921F stores the sprite buffer index (X) in $0408.
 * A hook at $01:921F swaps P2's record in and redirects to $01:920A once,
 * so P2 goes through the same drawer; the second arrival swaps back. */
#define DRAW_PC    0x01920Au
#define DRAWN_PC   0x01921Fu

#define STUB_PC    0x06E170u
#define POST_PC    0x06E175u

static int s_trace;
static int s_coop_on;
/* Cheat menu (src/cheats.c): P2 reads P1's pad instead of her own. */
int g_mickey_mirror_input;
int g_mickey_swap_input;               /* cheats.c: P1 plays with pad 2, P2 with pad 1 */
static int s_spawn2;                   /* 1 while P2's spawn pass runs (split) */
static int s_in_level;                 /* the level HUD is up (set each frame) */
static uint8_t s_shadow[0x2000];

static void swap_record(void)
{
    uint8_t t[REC_LEN];
    memcpy(t, g_ram + REC, REC_LEN);
    memcpy(g_ram + REC, g_ram + CO_REC, REC_LEN);
    memcpy(g_ram + CO_REC, t, REC_LEN);
}

/* Player globals the player code keeps outside its record (from
 * MQ_COOP_TRACE): hitbox $17F0-$17FF, the player block $1950-$19AF (hurt
 * $1957, mode $1958, animation $1960, ...; $197D-$1982 = last frame's
 * position, saved for P1 by $01:8471 and for P2 by coop_pre: the climber's
 * hook follows it at $00:9ECC), and "being hit" $0344. P2 has his own copy at $7F:F200,
 * swapped in with his record. */
#define CO_G2      0x1F200u
static void swap_bytes(uint32_t a, uint32_t b, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++) { uint8_t t = g_ram[a + i]; g_ram[a + i] = g_ram[b + i]; g_ram[b + i] = t; }
}
static void swap_globals(void)
{
    swap_bytes(0x17F0, CO_G2 + 0x00, 0x10);
    /* $1957-$19AF. Not $1950-$1956: the VRAM block allocator's use counts
     * and owners ($194F+X / $1953+X, $02:F5EF-$F66A, freed at $03:92F6) are
     * the game's, not a player's. Swapped, an object spawned in P2's context
     * (the 1-1 wizard, when Minnie starts the cutscene) got a block in use. */
    swap_bytes(0x1957, CO_G2 + 0x17, 0x59);
    swap_bytes(0x0344, CO_G2 + 0x70, 1);
    swap_bytes(0x02A0, CO_G2 + 0x71, 1);         /* hit / invincible flags */
    swap_bytes(0x0386, CO_G2 + 0x73, 1);         /* "in a sequence" (INC at $01:C6FF); only the costume
                                                    selector reads it ($01:F69A): per player, so one's
                                                    transformation doesn't block the other's confirm */
}
static void copy_globals_to_p2(void)
{
    memcpy(g_ram + CO_G2 + 0x00, g_ram + 0x17F0, 0x10);
    memcpy(g_ram + CO_G2 + 0x10, g_ram + 0x1950, 0x60);
    g_ram[CO_G2 + 0x70] = g_ram[0x0344];
    g_ram[CO_G2 + 0x71] = g_ram[0x02A0] & (uint8_t)~0x06;
    g_ram[CO_G2 + 0x73] = 0;
}

static void swap_pstate(void)
{
    uint8_t t[PSTATE_LEN];
    memcpy(t, g_ram + PSTATE, PSTATE_LEN);
    memcpy(g_ram + PSTATE, g_ram + CO_PSTATE, PSTATE_LEN);
    memcpy(g_ram + CO_PSTATE, t, PSTATE_LEN);
}

static void swap_p2_context(void);
static void swap_hook(void);
static void swap_lives(void)
{
    uint8_t t = g_ram[0x0372]; g_ram[0x0372] = g_ram[CO_LIVES2]; g_ram[CO_LIVES2] = t;
}

/* P2 picks a costume like P1's in-level selector ($01:F6B5): L / R (pad 2)
 * move a pick through the owned costumes (sound $36), and the costume button
 * ($02D6, held mask $02A6) puts it on, under the same conditions as P1's
 * ($01:F6B0-$F6D5: hearts, not hurt). Runs with P2's status, globals and pad
 * swapped in; the player code then plays the transformation itself.
 * CO_PICK2 = pick + 1, 0 = none. */
#define CO_PICK2   0x1F27Fu            /* $7F:F27F (not $F275: that is CO_HELD, the event hold, which wiped it) */
static void queue_sound(uint8_t id);
static uint16_t rd16(uint32_t a);
static void wr16(uint32_t a, uint16_t v);
static void p2_costume_select(void)
{
    uint8_t pressed = g_ram[0x02D2];   /* select_pad2 put her pad (or P1's, mirrored) there */
    int dir = (pressed & 0x10) ? -1 : (pressed & 0x20) ? 1 : 0;   /* R / L, as $F706 / $F6E3 */
    int worn = g_ram[COSTUME] & 3;
    int pick = g_ram[CO_PICK2] ? (g_ram[CO_PICK2] - 1) & 3 : worn;
    if (g_ram[CO_PICK2] && pick != 0 && !g_ram[OWNED + pick]) { g_ram[CO_PICK2] = 0; pick = worn; }
    if (!g_ram[PSTATE + 1]) return;                                 /* no hearts: as $F6B0 */
    if (dir) {
        int c = pick, n = 0;
        for (int i = 1; i < 4; i++) if (g_ram[OWNED + i]) n++;
        if (!n) return;                                             /* nothing to pick */
        for (int i = 0; i < 4; i++) {
            c = (c + dir) & 3;
            if (c == 0 || g_ram[OWNED + c]) break;
        }
        g_ram[CO_PICK2] = (uint8_t)(c + 1);
        queue_sound(0x36);
        return;
    }
    if (!g_ram[CO_PICK2] || !g_ram[0x02D6]) return;
    if (g_ram[COSTUME] != g_ram[COSTUME + 1]) return;               /* transforming */
    if (g_ram[0x1957] | g_ram[0x1992]) return;                      /* hurt */
    if (!g_ram[0x1958] && g_ram[0x195B]) return;
    g_ram[CO_PICK2] = 0;
    if (pick == worn) return;
    g_ram[COSTUME - 1] = g_ram[COSTUME];
    g_ram[COSTUME] = (uint8_t)pick;
}

/* Costume effects. The transformation ($01:DB68) reloads, from $01:DC7E,
 * the body palette (OBJ palette 0, $01:AABB with costume+$0C) and, from
 * $01:DCA4, the effect palette (OBJ palette 1, costume+$2D) and the effect
 * tiles (VRAM words $6200-$65FF, list at $00:C6CD). Both belong to P1 now:
 * P2's pass skips the two loads (she is drawn natively, and her shots are
 * redrawn natively from her costume's tiles, see fx_redraw). */
#define BODYPAL_PC 0x01DC84u           /* JSL $01:AABB (body palette) */
#define FXLOAD_PC  0x01DCA4u
static uint16_t s_fx_pal[4][16];
static uint16_t s_fx_pal_dst[4], s_fx_pal_n[4];
static uint8_t  s_fx_tiles[4][4][8];
static int      s_fx_ntiles[4];
static int      s_fx_ok;
static uint16_t s_fx_vram[4][0x400];   /* VRAM words $6200-$65FF as costume c loads them */

static void fx_capture(const uint8_t *rom, size_t size)
{
#define ROFF(b, pc) ((size_t)((b) & 0x7F) * 0x8000 + ((pc) - 0x8000))
    if (size < ROFF(0x1F, 0xFFFF)) return;
    for (int c = 0; c < 4; c++) {
        size_t t = ROFF(0x1F, 0xE15A) + (size_t)(c + 0x2D) * 6;
        uint16_t src = (uint16_t)(rom[t] | rom[t + 1] << 8), n = (uint16_t)(rom[t + 2] | rom[t + 3] << 8);
        uint16_t dst = (uint16_t)(rom[t + 4] | rom[t + 5] << 8);
        if (n > 16 || dst > 0x1E0) return;
        s_fx_pal_n[c] = n; s_fx_pal_dst[c] = dst;
        for (int i = 0; i < n; i++) {
            size_t a = ROFF(0x1F, 0xE15A) + src + (size_t)i * 2;
            s_fx_pal[c][i] = (uint16_t)(rom[a] | rom[a + 1] << 8);
        }
        s_fx_ntiles[c] = 0;
        if (!c) continue;
        uint8_t y = rom[ROFF(0x00, 0xC6CD) + c];
        for (int k = 0; k < 4; k++) {
            const uint8_t *e = rom + ROFF(0x00, 0xC6CE) + y + k * 8;
            memcpy(s_fx_tiles[c][k], e, 8);
            s_fx_ntiles[c]++;
            uint16_t v = (uint16_t)(e[0] | e[1] << 8), src = (uint16_t)(e[2] | e[3] << 8);
            unsigned bank = e[4], n = (unsigned)(e[5] | e[6] << 8);
            size_t a = ROFF(bank, src);
            for (unsigned w = 0; w < n / 2; w++) {
                unsigned d = (unsigned)(v - 0x6200) + w;
                if (v < 0x6200 || d >= 0x400 || a + w * 2 + 1 >= size) break;
                s_fx_vram[c][d] = (uint16_t)(rom[a + w * 2] | rom[a + w * 2 + 1] << 8);
            }
            if (!e[7]) break;
        }
    }
    s_fx_ok = 1;
#undef ROFF
}

static uint16_t rd16(uint32_t a) { return (uint16_t)(g_ram[a] | g_ram[a + 1] << 8); }
static void wr16(uint32_t a, uint16_t v) { g_ram[a] = (uint8_t)v; g_ram[a + 1] = (uint8_t)(v >> 8); }

/* Cheat menu: P2's per-player bytes while she is in play (NULL otherwise).
 * State is $02B0-$02B9 laid out like P1's; lives is a single byte; the
 * record is her slot-0 object ($50 bytes) and the timer her $033F. */
uint8_t *MickeyCoopP2State(void) { return s_coop_on && g_ram[CO_ACTIVE] && g_ram[CO_PINIT] ? g_ram + CO_PSTATE : NULL; }
uint8_t *MickeyCoopP2Lives(void) { return s_coop_on && g_ram[CO_ACTIVE] ? g_ram + CO_LIVES2 : NULL; }
uint8_t *MickeyCoopP2Record(void) { return s_coop_on && g_ram[CO_ACTIVE] ? g_ram + CO_REC : NULL; }
uint8_t *MickeyCoopP2HurtTimer(void) { return s_coop_on && g_ram[CO_ACTIVE] ? g_ram + CO_BASE + 0xDC : NULL; }

/* Swapped controls: $01:BBE4 reads both pads into $02C8/$02CA (held) and
 * $02CC/$02CE (pressed, from the last held); $01:BC01 then uses them. The
 * two pads are swapped in place before $BC01 and put back before the next
 * $BBE4, so its edge detection still sees each pad's own last state. */
static int s_pads_swapped;
static void swap_pads_ram(void)
{
    swap_bytes(0x02C8, 0x02CA, 2);
    swap_bytes(0x02CC, 0x02CE, 2);
    s_pads_swapped ^= 1;
}
static void on_pad_read(CpuState *c, uint32_t pc) { (void)c; (void)pc; if (s_pads_swapped) swap_pads_ram(); }
static void on_pad_select(CpuState *c, uint32_t pc)
{
    (void)c; (void)pc;
    if (s_coop_on && g_mickey_swap_input && !s_pads_swapped) swap_pads_ram();
}

/* Balloon on purpose, like the distance one (no life, hearts kept), when
 * the partner is in play: L + R + Select pressed together (one of them this
 * frame), or a request from cheats.c (the keyboard's l2 key).
 * Position swap: a request from cheats.c (key I) trades Mickey's and
 * Minnie's places. Between frames: REC = P1, CO_REC = P2. */
static int alive(int p);
static int balloon_safe(int p);
static void distance_balloon(int p);
/* Same as $01:BC01 with pad index 1. */
static void select_pad2(void)
{
    uint16_t held = rd16(0x02CA), pressed = rd16(0x02CE);
    if (g_mickey_mirror_input) { held = rd16(0x02C8); pressed = rd16(0x02CC); }
    uint16_t m0 = rd16(0x02A2), m1 = rd16(0x02A4), m2 = rd16(0x02A6);
    wr16(0x02D0, held);
    wr16(0x02D2, pressed);
    g_ram[0x02D4] = (held & m0) != 0;
    g_ram[0x02D5] = (held & m1) != 0;
    g_ram[0x02D6] = (held & m2) != 0;
    g_ram[0x02D7] = (pressed & m0) != 0;
    g_ram[0x02D8] = (pressed & m1) != 0;
    g_ram[0x02D9] = 0;                 /* the original never sets it either */
}

/* ---- Death, balloon respawn and the shared camera ----------------------
 *
 * Stock death (player coroutine, $01:DE8D when hearts $02B1 hit 0):
 *   $01:DF1D  stop music ($F1), death pose, jingle ($4F), hop up
 *   $01:DF41  INC $1D8D / $1D8F: freeze the camera (read at $01:C4DC/$C530)
 *   $01:DF47  20 + 60 frames falling off the screen
 *   $01:DF65  fade, then $DF90: DEC lives ($0372), game over or restart;
 *             $DF9B in 2P swaps players ($0289, $01:8DFE) -- alternating play.
 * Co-op, while the partner is still in play (or coming back):
 *   the dying player keeps the pose, hop and fall, without the music stop,
 *   jingle or camera freeze, takes one life from the shared pool, and at
 *   $DF65 is parked in a stub instead ($06:E1A0: BRK #0 : BRA -4), hidden.
 *   After a moment he comes back as a balloon at the top of the screen that
 *   his pad steers; jump/attack (or a timeout) pops it and the coroutine is
 *   sent to $01:DEE4, the game's own end of a hit: it sets the invincibility
 *   bit (record +8 bit 4) and timer $033F ($BD frames, blinking).
 *   Out of lives: he stays out (hidden) until the level restarts.
 * When nobody else is in play the stock path runs, in P1's pass: a P2 that
 *   dies last is parked and P1's parked coroutine is sent to $DF65. The 2P
 *   swaps ($01:DF9B, game over $00:9BAD) are skipped.
 *
 * Camera: $01:84FE calls $01:C4C9 once a frame after the object loop; it
 * steers $1AF1/$1AF5 toward P1 ($049C/$049F). In co-op the hook puts the
 * midpoint of the players in play there and restores it at $C565 / $C4C6;
 * the players are kept inside the screen horizontally. */
enum { PH_ALIVE, PH_DYING, PH_WAIT, PH_BALLOON, PH_OUT, PH_FINAL };
#define CO_PL(p)    (CO_BASE + ((p) ? 0xD2u : 0x04u))   /* 8 bytes per player */
#define PL_PHASE    0
#define PL_PARKED   1
#define PL_TIMER    2                      /* word */
#define PL_BX       4                      /* word, world x of the feet */
#define PL_BY       6                      /* word */
#define CO_RESTART  (CO_BASE + 0xDA)       /* P2 died last: P1 runs the stock end */
#define CO_INP2     (CO_BASE + 0xDB)       /* 1 during P2's pass */
#define CO_INV2     (CO_BASE + 0xDC)       /* P2's $033F (invincibility timer) */
#define CO_MUSIC    (CO_BASE + 0x0C)       /* last level music id */
#define CO_ESWAP    (CO_BASE + 0x0D)       /* 1 = P2 swapped in for an enemy's touch test */
#define CO_FALL     (CO_BASE + 0x0E)       /* extra fall frames, safety cap */
static int s_snd_trace;
#define CO_CAM      (CO_BASE + 0x6A)       /* saved $049C/$049F, +4 = valid */
#define INVULN      0x033Fu
#define LIVES       0x0372u

#define PARK_PC      0x06E1A0u
#define DEATH_PC     0x01DF1Du
#define JINGLE_PC    0x01DF26u
#define FREEZE_PC    0x01DF41u
#define FADE_PC      0x01DF65u
#define SWAP_PC      0x01DF9Bu
#define GAMEOVER_PC  0x009BADu
#define CAM_IN_PC    0x01C4C9u
#define CAM_OUT_PC   0x01C565u
#define CAM_OUT2_PC  0x01C4C6u

#define WAIT_FRAMES      60                /* hidden after the fall */
#define BALLOON_MIN      45                /* before a button can pop it */
#define BALLOON_MAX      360               /* pops by itself */

int MickeyWsExtra(void);                   /* widescreen.c: visible margin per side */
static uint8_t *pl(int p) { return g_ram + CO_PL(p); }
static int cur_player(void) { return g_ram[CO_INP2] ? 1 : 0; }
/* Player p's record: whichever is in slot 0 right now. */
static uint32_t rec_of(int p) { return (p == cur_player()) ? REC : CO_REC; }
static int in_play(int p)
{
    if (p == 1 && !g_ram[CO_ACTIVE]) return 0;
    return pl(p)[PL_PHASE] <= PH_BALLOON;
}
static int alive(int p) { return (p == 0 || g_ram[CO_ACTIVE]) && pl(p)[PL_PHASE] == PH_ALIVE; }
static void redirect(uint32_t pc) { interp_bridge_pre_opcode_redirect(pc); }

/* Sound queue ($01:97FC: $030A+$0308 = A). $40-$EF are music ($42 = 1-1,
 * $4F = the death jingle), $F0+ commands ($F1 stops the music), lower ids
 * are effects. The last level music is kept so it can come back after a
 * co-op death jingle. */
static void on_sound(CpuState *cpu, uint32_t pc24)
{
    (void)pc24;
    uint8_t a = (uint8_t)cpu->A;
    if (s_snd_trace) fprintf(stderr, "snd %02X\n", a);
    if (a >= 0x40 && a < 0xF0 && a != 0x4F) g_ram[CO_MUSIC] = a;
}

/* The hook above does not see every queued id (the level music, $42 in 1-1,
 * gets there without it), so between frames the ring itself is read: every
 * entry written since the last look ($0308 = write index). */
static void music_watch(void)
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

static void queue_sound(uint8_t id)
{
    uint8_t x = g_ram[0x0308] & 0x1F;
    g_ram[0x030A + x] = id;
    g_ram[0x0308] = (uint8_t)((x + 1) & 0x1F);
}

static void death_reset(void)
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
static void on_death(CpuState *cpu, uint32_t pc24)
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

/* $01:DCF6: fell into a pit (hidden already). Stock: music stop, jingle,
 * wait, fade, $DF90 lose a life and restart the level. In co-op, while the
 * partner is in play, it is a death like the hearts one: one life, then the
 * balloon (or out). When nobody else is in play the stock path runs; for P2
 * it runs in P1's pass, as on_fade does for a last P2 death. */
#define PIT_PC     0x01DCF6u
static void park(int p);
static void on_pit(CpuState *cpu, uint32_t pc24)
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

static void on_body_pal(CpuState *c, uint32_t pc)
{
    (void)c; (void)pc;
    if (s_coop_on && g_ram[CO_INP2]) interp_bridge_pre_opcode_redirect(0x01DC88);
}
static void on_fx_load(CpuState *c, uint32_t pc)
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
static void on_freeze(CpuState *c, uint32_t pc) { (void)c; (void)pc; if (soft_death()) redirect(0x01DF47); }

static void park(int p)
{
    g_ram[REC + 0x08] = (uint8_t)((g_ram[REC + 0x08] & ~0x08) | 0x10);   /* hidden, untouchable */
    g_ram[0x0344] = 0;                     /* "being hit": blocks pause */
    pl(p)[PL_PARKED] = 1;
    redirect(PARK_PC);
}

/* $01:DF65: off the screen; stock fades out and restarts here. */
static void on_fade(CpuState *cpu, uint32_t pc24)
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

static void on_swap(CpuState *c, uint32_t pc) { (void)c; (void)pc; if (s_coop_on) redirect(0x01DFB2); }
/* $01:DF90 DEC $0372 / $01:DF93 BPL: when P2 died last, the life is hers. */
static void on_lives_dec(CpuState *c, uint32_t pc)
{
    (void)c;
    if (!s_coop_on || !g_ram[CO_FINAL2]) return;
    swap_lives();
    if (pc == 0x01DF93u) g_ram[CO_FINAL2] = 0;
}
/* Level clear ($01:C996) and the game-over screen ($00:B4F2) swap players in
 * alternating 2P; co-op keeps P1 as P1. */
static void on_clear_swap(CpuState *c, uint32_t pc) { (void)c; (void)pc; if (s_coop_on) redirect(0x01C9A7); }
static void on_continue(CpuState *c, uint32_t pc)
{
    (void)c; (void)pc;
    if (!s_coop_on) return;
    g_ram[CO_L2RESET] = 1;
    redirect(0x00B4F7);
}
static void on_new_game(CpuState *c, uint32_t pc) { (void)c; (void)pc; g_ram[CO_L2RESET] = 1; g_ram[CO_PINIT] = 0; }
/* $01:84F7 JSR $854E places the carried object in slot 0's hands, after the
 * object loop, for P1 only. Run it again with P2's context when she carries. */
static void on_hold(CpuState *c, uint32_t pc)
{
    (void)c; (void)pc;
    if (!s_coop_on || s_spawn2) return;
    if (g_ram[CO_HOLD2]) { swap_p2_context(); g_ram[CO_HOLD2] = 0; return; }
    if (!g_ram[CO_ACTIVE] || !g_ram[CO_G2 + 0x10 + 0x11] || pl(1)[PL_PARKED]) return;   /* P2's $1961 */
    swap_p2_context();
    g_ram[CO_HOLD2] = 1;
    redirect(0x0184F7);
}
/* Per-frame routines after the object loop that only look at slot 0 (P1).
 *
 * $01:857A (JSR from $01:8501): level wall. Until $02C4 / $02AD say otherwise,
 *   a player with Y < $200 is held at X <= $02C4. P2 gets the same clamp.
 * $01:89B3 (JSR from $01:8487): door / area-exit trigger. It tests P1's X/Y
 *   ($049C/$049F) against the door table at $FCB8 and, on a match, queues the
 *   area change ($02AC, $0373). P2 gets his own pass with his context swapped
 *   in, after P1's, unless P1's pass already started a change. The level
 *   reload that follows drops and respawns P2 (coop_pre), like any level start. */
#define CO_DOOR2   (CO_G2 + 0x72)       /* 1 = P2's door pass is running */
#define DOOR_CALL_PC  0x01848Au          /* JSR $89B3 */
#define DOOR_DONE_PC  0x01848Du          /* instruction after it */
static uint8_t s_door_area, s_door_flag;

static void on_wall(CpuState *c, uint32_t pc)
{
    (void)c; (void)pc;
    if (!s_coop_on || !g_ram[CO_ACTIVE] || !alive(1)) return;
    if (g_ram[0x02C4] | g_ram[0x02AD]) return;
    if (rd16(CO_REC + 0x0F) < 0x0200 && rd16(CO_REC + 0x0C) >= 0x02C4)
        wr16(CO_REC + 0x0C, 0x02C4);
}

static void on_door_call(CpuState *c, uint32_t pc)
{
    (void)c; (void)pc;
    if (g_ram[CO_DOOR2]) return;                    /* re-entry for P2: keep P1's snapshot */
    s_door_area = g_ram[0x02AC];
    s_door_flag = g_ram[0x0383];
}

static void on_door_done(CpuState *c, uint32_t pc)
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
static void fix_turn(void)
{
    if (!g_ram[0x0289]) return;
    swap_bytes(0x02A8, 0xC400, 0x20);
    swap_bytes(0x0362, 0xC480, 0x16);
    swap_bytes(0x1F8F0, 0x1F8F1, 1);
    g_ram[0x0289] = 0;
    fprintf(stderr, "coop: undid an alternating-2P swap\n");
}
static void on_gameover(CpuState *c, uint32_t pc) { (void)c; (void)pc; if (s_coop_on) redirect(0x009BB2); }

/* Parked coroutine, once per pass of its player. */
static void on_parked(CpuState *cpu, uint32_t pc24)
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
            if (t > 1) wr16(CO_PL(p) + PL_TIMER, (uint16_t)(t - 1));
            else if (t == 1) {
                wr16(CO_PL(p) + PL_TIMER, 0);
                if (g_ram[CO_MUSIC]) queue_sound(g_ram[CO_MUSIC]);
            }
            return;
        }
        if (s[PL_PHASE] != PH_WAIT) return;
        uint16_t t = rd16(CO_PL(p) + PL_TIMER);
        if (t > 1) { wr16(CO_PL(p) + PL_TIMER, (uint16_t)(t - 1)); return; }
        /* Come back as a balloon near the top, above the partner. */
        int bx = alive(o) ? rd16(orec + 0x0C) : camx + 128;
        if (bx < camx + 24 - MickeyWsExtra()) bx = camx + 24 - MickeyWsExtra();
        if (bx > camx + 232 + MickeyWsExtra()) bx = camx + 232 + MickeyWsExtra();
        wr16(CO_PL(p) + PL_BX, (uint16_t)bx);
        wr16(CO_PL(p) + PL_BY, (uint16_t)(camy + 72));
        wr16(CO_PL(p) + PL_TIMER, 0);
        s[PL_PHASE] = PH_BALLOON;
        if (g_ram[CO_MUSIC] && !(g_ram[CO_SOFT] >> p & 1)) queue_sound(g_ram[CO_MUSIC]);   /* after the jingle */
        fprintf(stderr, "coop: P%d balloon\n", p + 1);
    }
    /* Balloon: the pad of the player whose pass this is is in $02D0. */
    uint16_t held = rd16(0x02D0), pressed = rd16(0x02D2);
    int bx = (int16_t)rd16(CO_PL(p) + PL_BX), by = (int16_t)rd16(CO_PL(p) + PL_BY);
    uint16_t t = (uint16_t)(rd16(CO_PL(p) + PL_TIMER) + 1);
    wr16(CO_PL(p) + PL_TIMER, t);
    if (held & 0x0200) { bx--; g_ram[REC + 0x15] |= 1; }
    if (held & 0x0100) { bx++; g_ram[REC + 0x15] &= (uint8_t)~1; }
    if (held & 0x0800) by--;
    if (held & 0x0400) by++;
    if (!(t & 31)) by += (t & 32) ? 1 : -1;           /* gentle bob */
    /* inside the split screen's "too far" edges (split_far), with room */
    if (bx < camx + 32 - MickeyWsExtra()) bx = camx + 32 - MickeyWsExtra();
    if (bx > camx + 224 + MickeyWsExtra()) bx = camx + 224 + MickeyWsExtra();
    if (by < camy + 56) by = camy + 56;
    if (by > camy + 200) by = camy + 200;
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

static int s_split;
static int s_maxdist = -1, s_maxdist_ws = -1; /* shared screen: max px between players (4:3 / widescreen); <=0 = the screen width */
static int split_far(int lo, int hi);

/* Before the passes: notice a parked player the game took back itself
 * (level end, cutscene), and keep the players inside the screen. */
static void death_frame(void)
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

/* Enemies and P2. Every object measures and hurts "the player" through
 * slot 0 and the player globals: touch tests at $03:F95D / $03:FADE /
 * $03:FC4x / $02:BC4D compare against the hitbox $17F0-$17F6, damage
 * ($03:F424) writes $0490/$0498/$02B1 directly. So each object (slot 1-31,
 * run from $03:910F to $03:9139) sees one player for its whole turn: the
 * one that spawned it (shots, carried blocks) or else the nearest one in
 * play. When that is P2, P2's whole context is swapped into slot 0 for the
 * turn. Ownership: slots that appear during a player's own pass; an object
 * a player spawned (shots, the firefighter's hose $13, the climber's hook)
 * only ever sees that player, so it can't be killed by the partner's state
 * or collide with the partner. */
#define CO_OWNER   (CO_G2 + 0x80)       /* 4 bytes, bit n = slot n is P2's */
#define CO_OWNER1  (CO_G2 + 0x84)       /* 4 bytes, bit n = slot n is P1's */
#define CO_SNAP    (CO_G2 + 0x90)       /* 32 bytes, slot states before a player pass */

static void swap_p2_context(void)
{
    swap_record();
    swap_pstate();
    { uint8_t t = g_ram[INVULN]; g_ram[INVULN] = g_ram[CO_INV2]; g_ram[CO_INV2] = t; }
    swap_lives();
    swap_globals();
    swap_hook();
    g_ram[CO_INP2] ^= 1;
}

static int owner_p2(int n) { return (g_ram[CO_OWNER + (n >> 3)] >> (n & 7)) & 1; }
static int owner_p1(int n) { return (g_ram[CO_OWNER1 + (n >> 3)] >> (n & 7)) & 1; }
/* v: 0 = nobody (enemies, items), 1 = P1, 2 = P2 */
static void set_owner(int n, int v)
{
    uint8_t m = (uint8_t)(1u << (n & 7));
    g_ram[CO_OWNER + (n >> 3)] &= (uint8_t)~m;
    g_ram[CO_OWNER1 + (n >> 3)] &= (uint8_t)~m;
    if (v == 2) g_ram[CO_OWNER + (n >> 3)] |= m;
    if (v == 1) g_ram[CO_OWNER1 + (n >> 3)] |= m;
}

static int dist(uint32_t rec, const uint8_t *e)
{
    int dx = (int16_t)(rd16(rec + 0x0C) - (uint16_t)(e[0x0C] | e[0x0D] << 8));
    int dy = (int16_t)(rd16(rec + 0x0F) - (uint16_t)(e[0x0F] | e[0x10] << 8));
    return (dx < 0 ? -dx : dx) + (dy < 0 ? -dy : dy);
}

/* ---- P2's costume effects, drawn natively ------------------------------
 * The sprite build draws slots 1-30 through $01:926E: $01:927A JSR $9289
 * with D = the object and X = the sprite buffer index, $01:927D after it
 * (X past the object's sprites); $01:925C ends the build (high table done).
 * Sprites of a P2-owned object that use the effect tiles ($20-$5F, name
 * table 0) with the effect palette 1, while P1's costume is loaded and hers
 * differs, are hidden and drawn as PPU extra objects from her costume's
 * tiles and palette (captured from the ROM), in the same OAM slot. */
#include "snes/ppu.h"
void MickeyCoopFxObjects(const PpuExtraObject *o, size_t n);   /* coop_skin.c */
int MickeyCoopSkinP2Cam(const PpuExtraObject *o, int *cx, int *cy);   /* coop_skin.c */
#define FX_MAX     64
#define FX_SEGS    32
static struct { uint16_t x0, x1; uint8_t costume; } s_fx_seg[FX_SEGS];
static int s_fx_nseg, s_fx_shown;
static uint16_t s_fx_d, s_fx_x;
static PpuExtraObject s_fx_obj[FX_MAX];
static uint16_t s_fx_px[FX_MAX][32 * 32];

static int s_build2;                   /* 1 while the sprite build runs again for P2's view */
static void on_build_start(CpuState *c, uint32_t pc) { (void)c; (void)pc; if (!s_build2) s_fx_nseg = 0; }
/* Sprites [x0, x1) of the buffer belong to P2: redraw them with her costume. */
static void fx_add_seg(uint16_t x0, uint16_t x1)
{
    int mine = g_ram[CO_PSTATE + 4] & 3, p1 = g_ram[PSTATE + 4] & 3;
    if (!mine || mine == p1 || s_fx_nseg >= FX_SEGS) return;
    s_fx_seg[s_fx_nseg].x0 = x0;
    s_fx_seg[s_fx_nseg].x1 = x1;
    s_fx_seg[s_fx_nseg].costume = (uint8_t)mine;
    s_fx_nseg++;
}
static void on_obj_draw(CpuState *c, uint32_t pc) { (void)pc; s_fx_d = c->D; s_fx_x = c->X; }
static void on_obj_drawn(CpuState *c, uint32_t pc)
{
    (void)pc;
    if (s_build2) return;
    if (!s_coop_on || !s_fx_ok || !g_ram[CO_ACTIVE] || s_fx_nseg >= FX_SEGS) return;
    uint16_t d = s_fx_d;
    if (d < 0x04E0 || d >= 0x0E90 || (d - 0x0490) % 0x50 || c->X <= s_fx_x) return;
    if (!owner_p2((d - 0x0490) / 0x50)) return;
    if (g_ram[d + 6] == 0x5E) return;          /* the transformation tent: its own tiles */
    fx_add_seg(s_fx_x, (uint16_t)c->X);
}

/* The climber's hook and rope are slot 31 ($0E40, type $0F, +0 = 1 while
 * out), one for the game: the player code only throws it when it is free
 * ($01:CDD3). So P2 has her own hook record (CO_HOOK2), swapped into $0E40
 * with the rest of her context (her pass, her objects' turns). Slot 31 in
 * the object loop is P1's hook; after its turn ($03:9139) P2's is run once
 * more with her context in (on_slot_end). It is drawn right after the
 * player by $01:9222 JSL $00:9EF7 (from its own fields; the buffer index
 * ends up in $0408): at $01:9226 P2's hook is swapped in and drawn again,
 * and that range goes to the native effect redraw (her costume's tiles). */
/* $7F:F4A0, $50 bytes. Not $7F:F940: $7F:F900+type is the game's per-type
 * VRAM allocation table ($02:F4C7), and her hook there gave the wizard of the
 * 1-1 cutscene (type $40) the tiles of another object. $7F:F300 is a table
 * indexed by animation set x2 ($01:9064, up to $F327 in every dump seen);
 * $F500 is indexed by type x2 upward; nothing else in the ROM reaches $F4xx. */
#define CO_HOOK2   0x1F4A0u
static void swap_hook(void) { swap_bytes(0x0E40, CO_HOOK2, REC_LEN); }
static int s_hook2_draw;
static uint16_t s_hook2_x0;
static void on_hook_drawn(CpuState *c, uint32_t pc)
{
    (void)c; (void)pc;
    if (!s_coop_on) return;
    if (s_hook2_draw) {                    /* her hook is drawn: swap back */
        swap_hook();
        s_hook2_draw = 0;
        uint16_t x1 = rd16(0x0408);
        if (s_fx_ok && x1 > s_hook2_x0) fx_add_seg(s_hook2_x0, x1);
        return;
    }
    if (!g_ram[CO_ACTIVE] || !g_ram[CO_HOOK2] || !(g_ram[CO_HOOK2 + 8] & 0x08)) return;
    s_hook2_x0 = rd16(0x0408);
    swap_hook();
    s_hook2_draw = 1;
    interp_bridge_pre_opcode_redirect(0x019222);
}

static uint16_t fx_word(int c, unsigned a)
{
    a &= 0x7FFF;
    if (a >= 0x6200 && a < 0x6600) return s_fx_vram[c][a - 0x6200];
    return g_ppu ? g_ppu->vram[a] : 0;
}

static void on_build_end(CpuState *cpu, uint32_t pc)
{
    (void)cpu; (void)pc;
    if (s_build2) return;
    static const uint8_t sizes[8][2] = { {8,16},{8,32},{8,64},{16,32},{16,64},{32,64},{16,32},{16,32} };
    int n = 0;
    if (!g_ppu) { s_fx_nseg = 0; return; }
    unsigned base = (unsigned)(g_ppu->obsel & 7) << 13;
    for (int k = 0; k < s_fx_nseg; k++) {
        int c = s_fx_seg[k].costume;
        for (unsigned x = s_fx_seg[k].x0; x < s_fx_seg[k].x1 && x < 0x200 && n < FX_MAX; x += 4) {
            uint8_t *o = g_ram + OAM_BUF + x;
            unsigned i = x >> 2, tile = o[2], attr = o[3];
            if (o[1] >= 224 || (attr & 1) || ((attr >> 1) & 7) != 1 || tile < 0x20 || tile >= 0x60) continue;
            uint8_t hi = (uint8_t)(g_ram[0xFC80 + (i >> 2)] >> ((i & 3) * 2));
            int sz = sizes[g_ppu->obsel >> 5][(hi >> 1) & 1];
            int sx = o[0] | ((hi & 1) << 8);
            if (sx >= 256) sx -= 512;
            int hf = attr & 0x40, vf = attr & 0x80;
            uint16_t *px = s_fx_px[n];
            for (int y = 0; y < sz; y++)
                for (int xx = 0; xx < sz; xx++) {
                    int u = hf ? sz - 1 - xx : xx, v = vf ? sz - 1 - y : y;
                    unsigned t = ((tile & 0xF0) + ((v >> 3) << 4)) & 0xF0;
                    t |= (tile + (u >> 3)) & 0x0F;
                    unsigned a = base + t * 16 + (v & 7);
                    uint16_t w0 = fx_word(c, a), w1 = fx_word(c, a + 8);
                    int b = 7 - (u & 7);
                    int ci = ((w0 >> b) & 1) | ((w0 >> (b + 8)) & 1) << 1 | ((w1 >> b) & 1) << 2 | ((w1 >> (b + 8)) & 1) << 3;
                    px[y * sz + xx] = ci ? (uint16_t)(0x8000 | (s_fx_pal[c][ci] & 0x7FFF)) : 0;
                }
            PpuExtraObject *e = &s_fx_obj[n++];
            memset(e, 0, sizeof *e);
            e->x = sx; e->y = o[1];
            e->width = e->height = e->stride = (uint16_t)sz;
            e->priority = (uint8_t)((attr >> 4) & 3);
            e->oamSlot = (uint8_t)(i & 0x7F); e->order = 1;
            e->pixels = px;
            o[1] = 0xE0;                       /* hide the game's sprite */
        }
    }
    s_fx_nseg = 0;
    if (n || s_fx_shown) MickeyCoopFxObjects(n ? s_fx_obj : NULL, (size_t)n);
    s_fx_shown = n;
}

/* Drop the player-tile uploads ($6000-$61FF, P1's) queued since count c0
 * while P2's context was in. 0 = the queue looks broken. */
static int gfxq_drop_player(unsigned c0)
{
    unsigned c1 = g_ram[GFXQ], k = c0;
    if (c0 > 16 || c1 > 16 || c1 < c0) return 0;
    for (unsigned i = c0; i < c1; i++) {
        uint16_t dst = rd16(GFXQ + 1 + i * 8);
        if (dst >= 0x6000 && dst < 0x6200) continue;
        if (k != i) memmove(g_ram + GFXQ + 1 + k * 8, g_ram + GFXQ + 1 + i * 8, 8);
        k++;
    }
    g_ram[GFXQ] = (uint8_t)k;
    return 1;
}
static uint8_t s_eswap_q;              /* queue count when P2's context went in for an object */

/* Scripted events (cutscenes). An object takes the player over: it waits
 * until "the player" ($049C, slot 0) passes a spot, then INC $0383 (stops
 * the clock), sets $0498 bit 7 and points the record's resume PC at a
 * script (e.g. $02:87E5, the 1-1 house: $02:882B PC = $01:DAEA, walk to
 * $0390, dialogue; $02:845E gives control back, STZ $0383). Other events
 * do the same ($02:856F, $02:BF39, $03:CBB7). In co-op the object sees the
 * nearest player each turn, so it took whoever was nearest and then
 * switched to the other one. Now: an INC of $0383 in an object's turn
 * starts an event for the player whose context was in; until $0383 is 0
 * again every unowned object sees that player, and the partner is put
 * beside him and held ($06:E1A4: BRK #0 : SEP #$30 : JSL $01:9402 : BRA,
 * his resume PC kept and given back after). While held he keeps his offset
 * from the event's player and copies his body: state, frame and metasprite
 * while that player stands, walks or jumps (same costume), else his own
 * idle frame (the script's talking poses aren't copied). $01:9402 in the
 * stub uploads his tiles when the frame changes (P1; P2's are dropped and
 * drawn by the skin). */
#define CO_EV      (CO_G2 + 0x74)       /* 0 none, 1 = P1's event, 2 = P2's */
#define CO_HELD    (CO_G2 + 0x75)       /* 1 = the partner is held; +1..+4 his +2..+5, +5 his +8,
                                           +6 1 = talking started (idle from then on), +7 the event's player, +8/+9 his x offset */
#define HOLD_PC    0x06E1A4u
static uint8_t s_ev_0383;
static int s_ev_ctx = -1;              /* player whose context the object's turn ran with */

static int ev_player(void) { return g_ram[CO_EV] ? g_ram[CO_EV] - 1 : -1; }

static void ev_release(void)
{
    if (!g_ram[CO_HELD]) return;
    /* the held one is the partner of the event's player; his record is in
     * slot 0 when this runs (his pass) or in CO_REC / REC otherwise */
    int p = 1 - (g_ram[CO_HELD + 7] & 1);
    uint32_t r = rec_of(p);
    if (g_ram[r + 5] == 0x06 && rd16(r + 3) >= 0xE1A4 && rd16(r + 3) <= 0xE1AD) {
        memcpy(g_ram + r + 2, g_ram + CO_HELD + 1, 4);
    }
    g_ram[CO_HELD] = 0;
    fprintf(stderr, "coop: P%d released\n", p + 1);
}

/* The held one (in slot 0) follows the event's player (record tr). */
static void ev_mimic(uint32_t tr)
{
    wr16(REC + 0x0C, (uint16_t)(rd16(tr + 0x0C) + rd16(CO_HELD + 8)));
    wr16(REC + 0x0F, rd16(tr + 0x0F));
    g_ram[REC + 0x0B] = g_ram[tr + 0x0B];
    g_ram[REC + 0x0E] = g_ram[tr + 0x0E];
    g_ram[REC + 0x15] = (uint8_t)((g_ram[REC + 0x15] & ~1) | (g_ram[tr + 0x15] & 1));
    for (int i = 0x19; i <= 0x20; i++) g_ram[REC + i] = 0;
    g_ram[REC + 0x26] = 0x7F;               /* anim timer ($01:90A1 DEC +$26): no idle blink between copies */
    uint8_t st = g_ram[tr + 0x2D];
    uint16_t base = rd16(REC + 0x31);
    int body = st == 0x00 || st == 0x04 || st == 0x0C || st == 0x0E || st == 0x10;
    /* the first talking pose ends the copying for the rest of the event: the
     * script switches poses between lines, and copying in between made her
     * flicker between his frames and idle */
    if (!body) g_ram[CO_HELD + 6] = 1;
    if (body && !g_ram[CO_HELD + 6] && rd16(tr + 0x31) == base) {
        g_ram[REC + 0x2D] = st;
        g_ram[REC + 0x27] = g_ram[tr + 0x27];
        wr16(REC + 0x22, rd16(tr + 0x22));
    } else {                                /* talking poses: his idle frame */
        g_ram[REC + 0x2D] = 0;
        g_ram[REC + 0x27] = 0;
        wr16(REC + 0x22, (uint16_t)(0x2000 + base + rd16((uint16_t)(0x2000 + base))));
    }
}

/* Each player's pass (slot 0, before his coroutine runs). */
static void ev_pass(void)
{
    if (!g_ram[CO_EV]) return;
    int p = cur_player(), t = ev_player();
    if (!g_ram[CO_ACTIVE]) return;
    if (p == t) {                           /* either player's Start skips it */
        uint16_t st = rd16(p ? 0x02CC : 0x02CE) & 0x1000;
        wr16(0x02D2, (uint16_t)(rd16(0x02D2) | st));
        return;
    }
    if (g_ram[CO_HELD]) { ev_mimic(rec_of(t)); return; }
    if (!alive(p) || pl(p)[PL_PARKED]) return;
    uint32_t tr = rec_of(t);
    memcpy(g_ram + CO_HELD + 1, g_ram + REC + 2, 4);
    g_ram[CO_HELD + 5] = g_ram[REC + 8];
    g_ram[CO_HELD + 7] = (uint8_t)t;
    g_ram[CO_HELD + 6] = 0;                 /* no talking pose seen yet */
    int left = g_ram[tr + 0x15] & 1;
    int x = rd16(tr + 0x0C) + (left ? 0x18 : -0x18);
    if (x < 0) x = 0;
    wr16(REC + 0x0C, (uint16_t)x);
    g_ram[REC + 0x0B] = 0;
    wr16(REC + 0x0F, rd16(tr + 0x0F));
    g_ram[REC + 0x0E] = 0;
    g_ram[REC + 0x15] = (uint8_t)((g_ram[REC + 0x15] & ~1) | left);
    wr16(CO_HELD + 8, (uint16_t)(x - rd16(tr + 0x0C)));
    ev_mimic(tr);
    g_ram[REC + 0x08] |= 0x08;              /* shown (bit 4, untouchable, makes him blink) */
    wr16(REC + 0x03, (uint16_t)HOLD_PC);
    g_ram[REC + 0x05] = (uint8_t)(HOLD_PC >> 16);
    g_ram[CO_HELD] = 1;                     /* the loop resumes him in the stub */
    fprintf(stderr, "coop: event by P%d, P%d held at x=%04X\n", t + 1, p + 1, x);
}

/* Once a frame, before the passes: is the event over? */
static void ev_frame(void)
{
    if (!g_ram[CO_EV] && !g_ram[CO_HELD]) return;
    if (g_ram[0x0383] && g_ram[REC] && g_ram[CO_ACTIVE]) return;
    fprintf(stderr, "coop: event over\n");
    ev_release();
    g_ram[CO_EV] = 0;
}

/* ---- Split screen (option "split") -------------------------------------
 * The field is SPLIT_EXTRA px wider each side (widescreen.c), the camera
 * keeps the midpoint, and the frame is shown as two halves, one per player,
 * once they are more than half a frame apart. A player who would be pushed
 * out of the field (the partner ran ahead), or who is more than SPLIT_VLIM
 * below the partner, becomes a balloon at once: no life lost, hearts kept,
 * the music keeps playing. Runs between frames: REC = P1, CO_REC = P2. */
#define SPLIT_VLIM 180
static int s_vlim = SPLIT_VLIM;            /* MQ_COOP_VLIM */
static int s_split_view, s_split_a, s_split_b;   /* on, left/right player's screen x */
int MickeyWsBoss(void);                    /* widescreen.c: a (mid-)boss fight, shown at 4:3 */
#define CO_PREV    (CO_BASE + 0xA0)    /* last frame's x, y of P1 then P2 (in the unused swap scratch) */
int MickeyCoopSplit(void) { return s_coop_on && s_split; }

/* Can player p be taken out of play right now without breaking anything? */
static int balloon_safe(int p)
{
    if (!alive(p) || pl(p)[PL_PARKED] || g_ram[CO_EV] || g_ram[CO_HELD] || g_ram[0x0383]) return 0;
    if (g_ram[0x1D8D]) return 0;                                    /* boss arena */
    if (p == 0)
        return g_ram[0x02B1] && !g_ram[0x1957] && !g_ram[0x1961] && !g_ram[0x0E40] &&
               g_ram[COSTUME] == g_ram[COSTUME + 1];
    return g_ram[CO_PSTATE + 1] && !g_ram[CO_G2 + 0x17] && !g_ram[CO_G2 + 0x21] && !g_ram[CO_HOOK2] &&
           g_ram[CO_PSTATE + 3] == g_ram[CO_PSTATE + 4];
}

static void distance_balloon(int p)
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
static void lr_balloon(void)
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

static int s_dist_balloon;                 /* MQ_COOP_DBALLOON=1: distance balloon on (off for now) */
static int split_far(int lo, int hi)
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

/* ---- Second spawn camera (split screen) ---------------------------------
 * The game spawns and keeps objects only around its one camera: spawn
 * ($02:F21D, JSL at $01:84FA, once a frame) walks 32-px buckets
 * ($7E:C500) toward the camera ($1AF1/$1AF5) with its state at
 * $1F6A-$1F77, and the range test ($03:9213) kills an object whose distance
 * to the camera centre ($1DBC/$1DBE) is past the class's pair at $00:CD02.
 * In split mode a second, virtual camera follows P2: after the stock spawn
 * the spawner runs again with that camera and its own state (redirect back
 * to $01:84FA), and the range test also accepts objects near it. */
#define SPAWN_ST   0x1F6Au                 /* $1F6A-$1F77 */
#define SPAWN_LEN  14
static int s_sp2_valid;
static uint8_t s_sp2_state[SPAWN_LEN], s_sp1_state[SPAWN_LEN];
static uint16_t s_sp1_cam[2];
static int s_sp2_cam[2];                   /* P2's spawner camera, walks to cam2_pos */

/* Still shown in his half of the split: alive, or dying but not yet fallen
 * off the screen (parked at the end of the fall, $01:DF65). */
static int in_view(int p)
{
    if (p == 1 && !g_ram[CO_ACTIVE]) return 0;
    return pl(p)[PL_PHASE] <= PH_DYING && !pl(p)[PL_PARKED];
}

static int cam2_on(void)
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
static void cam_rooms(int *px, int *py, int e)
{
    int x = *px, y = *py;
    /* horizontally the whole wide field: camera - e .. camera + 255 + e */
    int l = x - e, r = x + 255 + e;
    if (page_missing(l, y) || page_missing(l, y + 255)) {
        int n = (l & ~0xFF) + 0x100;
        if (!page_missing(n, y) || !page_missing(n, y + 255)) x = n + e;
    } else if (page_missing(r, y) || page_missing(r, y + 255)) x = (r & ~0xFF) - 256 - e;
    if (page_missing(x, y) || page_missing(x + 255, y)) {
        if (!page_missing(x, y + 256) || !page_missing(x + 255, y + 256)) y = (y & ~0xFF) + 0x100;
    } else if (page_missing(x, y + 255) || page_missing(x + 255, y + 255)) y &= ~0xFF;
    *px = x; *py = y;
}

static void cam2_pos(int *cx, int *cy)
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
    cam_rooms(&x, &y, e);
    *cx = x; *cy = y;
}

/* $01:84FE, after the stock spawn: run it once more for P2's camera. */
static void on_spawn_done(CpuState *c, uint32_t pc)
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
    /* first time: start from P1's spawner, it walks 32 px a frame to P2 */
    if (!s_sp2_valid) {
        memcpy(s_sp2_state, s_sp1_state, SPAWN_LEN); s_sp2_valid = 1;
        s_sp2_cam[0] = s_sp1_cam[0]; s_sp2_cam[1] = s_sp1_cam[1];
    }
    /* The spawner only fills the 64-px strips at its window's edges (the Y
     * window is taken straight from $1AF5), so its camera must sweep: at most
     * 32 px a frame each way, or what lies inside P2's view never spawns. */
    int cx, cy;
    cam2_pos(&cx, &cy);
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
static void on_range_axis(CpuState *c, uint32_t pc)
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

/* $01:E1BA, pit test (fallen when y > camera y + $F8): P2 against her own
 * camera. $01:E1C4 = SEP #$20 : RTS, carry clear = fallen. */
static void on_pit_test(CpuState *c, uint32_t pc)
{
    (void)pc;
    if (!g_ram[CO_INP2] || !cam2_on()) return;
    int cx, cy;
    cam2_pos(&cx, &cy);
    c->_flag_C = (uint16_t)(cy + 0xF8) >= rd16(0x049F);
    redirect(0x01E1C4);
}

static void dbg_kill(CpuState *c, uint32_t pc)
{
    uint16_t d = c->D, x = rd16(d + 0x0C), p2 = rd16(CO_REC + 0x0C);
    if (d < 0x04E0 || d >= 0x0E90 || (x > p2 ? x - p2 : p2 - x) > 0x100) return;
    uint16_t sp = c->S;
    fprintf(stderr, "kill@%06X type=%02X x=%04X y=%04X f08=%04X stk=%02X%02X %02X%02X\n", pc, g_ram[d + 6], x, rd16(d + 0x0F), rd16(d + 8),
            g_ram[sp + 2], g_ram[sp + 1], g_ram[sp + 4], g_ram[sp + 3]);
}

static void dbg_alloc(CpuState *c, uint32_t pc)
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
static void on_spawn_entry(CpuState *c, uint32_t pc)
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

/* $02:F1B0, a level's spawn set-up: P2's spawner starts over. */
static void on_spawn_reset(CpuState *c, uint32_t pc) { (void)c; (void)pc; s_sp2_valid = 0; }

/* $03:9213 (D = object, X = class pair offset): in range of P2's camera too.
 * Out of range = carry set; $03:9210 is the stock in-range exit. */
static void on_range(CpuState *c, uint32_t pc)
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

/* The frame's two halves: latched before each frame, applied in draw_frame. */
#define SPLIT_HUD_H 48                            /* the HUD's lines: drawn without BG3, HUD put back on top */
static uint32_t *s_v1buf;                         /* P1's view without the HUD (lines < SPLIT_HUD_H) */
static int s_v1ok, s_v1cx, s_v1cy;
static uint8_t s_hudmask[1024 * SPLIT_HUD_H];   /* 1 = HUD pixel, from the last fresh P1 view */
static int s_v2ok, s_v2w, s_v2dx, s_v2dy, s_v2sx;   /* P2's view (MickeyCoopView2Render) */
static uint32_t *s_v2buf;
static int mid_pass(void) { return g_ram[CO_INP2] || g_ram[CO_ESWAP] || s_spawn2 || s_build2; }
static void split_frame(void)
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

/* "!" over the head of a player about to be ballooned by distance: the
 * partner is within SPLIT_WARN of the edge (split_far), or they are within
 * SPLIT_WARN of the vertical limit (both). Field coords of the feet. */
#define SPLIT_WARN 40
static int s_warn[2], s_warn_x[2], s_warn_y[2], s_warn_t;
static void split_warn_frame(void)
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
static void on_lock_wait(CpuState *c, uint32_t pc) { (void)c; (void)pc; s_lockwait_frame = snes_frame_counter; }

/* The lock itself waits for both players: a living player who is not on
 * P1's screen (camera - e + 16 .. camera + 240 + e) holds it back, so a
 * fight never starts with the partner left behind. $02:91E8 is the mid-boss
 * controller's "camera reached" exit (its wait: BRK at $02:91E4, then back to
 * the test); the stage bosses wait the same way in bank $03 (k_lock_go). */
static int both_near(void)
{
    if (!s_coop_on || !g_ram[CO_ACTIVE]) return 1;
    int e = MickeyWsExtra(), cam = rd16(0x1AF1);
    for (int p = 0; p < 2; p++) {
        if (!alive(p) || pl(p)[PL_PARKED]) continue;
        int x = rd16(rec_of(p) + 0x0C);
        if (x < cam + 16 - e || x > cam + 240 + e) return 0;
    }
    return 1;
}
/* { exit when the camera has arrived, the wait's BRK } */
#define LOCK_N 6
static const uint32_t k_lock_go[LOCK_N][2] = {
    { 0x0291E8u, 0x0291E4u },          /* mid-boss controller */
    { 0x03E45Du, 0x03E453u },          /* stage bosses: camera >= $300 */
    { 0x03E4E6u, 0x03E4DCu },          /*   >= $100 */
    { 0x03E621u, 0x03E617u },          /*   >= $200 */
    { 0x03E6C1u, 0x03E6B7u },          /*   >= $100 (kind $6C) */
    { 0x03CC2Bu, 0x03CC22u },          /*   high byte >= 1 (then camera x = $100) */
};
static void on_lock_go(CpuState *c, uint32_t pc)
{
    (void)c;
    /* (not s_lockwait_frame: its clamp would pull P2 onto P1's screen and
     * start the fight at once; she has to come back herself) */
    if (both_near()) return;
    for (int i = 0; i < LOCK_N; i++)
        if (k_lock_go[i][0] == pc) { redirect(k_lock_go[i][1]); return; }
}
static int lock_pending(void)
{
    if (g_ram[0x1D8D] || snes_frame_counter - s_lockwait_frame <= 2) return 1;
    for (int n = 1; n < 31; n++) {
        uint32_t b = 0x490 + 0x50 * n;
        if (g_ram[b] && g_ram[b + 6] == 0x6C) return 1;
    }
    return 0;
}

int MickeyCoopLockPending(void) { return lock_pending(); }   /* debug_collision.c */
int MickeyCoopCam2(int *cx, int *cy)                        /* debug_collision.c */
{
    if (!cam2_on() || !s_split_view) return 0;
    cam2_pos(cx, cy);
    return 1;
}

void MickeyWsCamSnap(void);                 /* widescreen.c */
int MickeyClampIndex(const CpuState *cpu)   /* X at $01:E502 (also widescreen.c) */
{
    return (cpu->P & 0x10) ? g_ram[0x1995] : rd16(0x1995);
}
static void on_screen_clamp(CpuState *cpu, uint32_t pc)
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
        if (lock_pending() && hi > cam + 240 + e) hi = cam + 240 + e;   /* not ahead of P1's screen */
        uint32_t a = (uint32_t)cpu->D + 0x0C;
        int x = rd16(a);
        if (x < lo) wr16(a, (uint16_t)lo);
        else if (x > hi) wr16(a, (uint16_t)hi);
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

/* ---- P2's view ----------------------------------------------------------
 * After the game's frame is drawn (end_sim_frame), the field is drawn once
 * more into s_v2buf from P2's camera (cam2_pos): the PPU and DMA are saved,
 * each scrolling layer's tilemap is rewritten around that camera from the
 * level's block map (the same data the game streams, see widescreen.c), its
 * scroll is moved by the cameras' difference (the parallax layer by its own
 * ratio), the OAM and the extra objects (P2's skin) are moved the same way,
 * the frame's raster journal is replayed, and everything is put back. */
#include "snes/snes.h"
#include "snes/dma.h"
#include "beam_frame_driver.h"
#include "common_cpu_infra.h"

static size_t s_v2_romsz;
int MickeyCoopSkinIsHud(const PpuExtraObject *o);   /* coop_skin.c */
static int s_v2bg[2], s_v2dh[2], s_v2dv[2];
static int s_v2orgh[4], s_v2orgv[4], s_v2wrh[4], s_v2wrv[4];

static uint16_t v2_rom16(uint8_t bank, uint16_t addr)
{
    if (addr < 0x8000 || !g_rom) return 0;
    size_t o = (size_t)(bank & 0x7F) * 0x8000 + (addr - 0x8000);
    return o + 1 < s_v2_romsz ? (uint16_t)(g_rom[o] | g_rom[o + 1] << 8) : 0;
}

/* Index of block (0, 0) in the block table, from the left column tracker
 * (2 columns left of the layer's camera, 1 row above it). */
static int v2_base_blk(uint32_t layer, int lcx, int lcy)
{
    uint16_t blk = rd16(layer + 2), off = rd16(layer + 4), q = rd16(layer + 8);
    int xin = (off & 0x1F) / 2 * 16 + ((q & 2) ? 8 : 0);
    int yin = ((off >> 5) & 15) * 16 + ((q & 4) ? 8 : 0);
    int bx = (lcx - 16 - xin + 128) >> 8, by = (lcy - 8 - yin + 128) >> 8;
    return (int)blk - by * 0x20 - bx * 2;
}

int MickeyWsLayerBlocks(uint32_t layer);          /* widescreen.c */
static uint16_t v2_tile(uint32_t layer, int base, int px, int py)
{
    if (px < 0) { int wb = MickeyWsLayerBlocks(layer); if (wb <= 0) return 0; px += wb * 256; }   /* wrapped */
    if (px < 0 || py < 0) return 0;
    uint8_t bank = g_ram[layer + 0x4C];
    uint32_t wbank = (g_ram[layer + 0x46] & 1) ? 0x10000u : 0;
    int bi = base + (py >> 8) * 0x20 + (px >> 8) * 2;
    uint16_t blk = rd16((0x1FC00u + (uint32_t)(bi & 0x3FF)) & 0x1FFFF);
    if (blk & 0x8000) blk = 0;
    uint16_t off = (uint16_t)(((py >> 4) & 15) * 0x20 + ((px >> 4) & 15) * 2);
    uint16_t mt = (uint16_t)(rd16((wbank + (uint16_t)(blk + off)) & 0x1FFFF) | 0x8000);
    return v2_rom16(bank, (uint16_t)(mt + ((px & 8) ? 2 : 0) + ((py & 8) ? 4 : 0)));
}

static void v2_scroll(void)
{
    for (int l = 0; l < 2; l++) {
        int i = s_v2bg[l];
        if (i < 0) continue;
        int h = g_ppu->hScroll[i], v = g_ppu->vScroll[i];
        if (h != s_v2wrh[i]) s_v2orgh[i] = h;          /* a new value from the journal */
        if (v != s_v2wrv[i]) s_v2orgv[i] = v;
        s_v2wrh[i] = g_ppu->hScroll[i] = (uint16_t)((s_v2orgh[i] + s_v2dh[l]) & 0x3FF);
        s_v2wrv[i] = g_ppu->vScroll[i] = (uint16_t)((s_v2orgv[i] + s_v2dv[l]) & 0x3FF);
    }
}

/* BG3 (the HUD) hidden on the HUD's lines of the extra views */
static uint8_t s_v2mask;
static void v2_hud_mask(unsigned line)
{
    g_snes_ppu_dbg_layer_mask = line < SPLIT_HUD_H ? (uint8_t)(s_v2mask & ~4) : s_v2mask;
}

static void v2_observer(const struct Ppu *pp, unsigned line, void *ctx)
{
    (void)pp; (void)ctx;
    v2_scroll();
    v2_hud_mask(line + 1);
}

static void v1_observer(const struct Ppu *pp, unsigned line, void *ctx)
{
    (void)pp; (void)ctx;
    v2_hud_mask(line + 1);
}

/* $01:853D, after the sprite build ($01:910E + $01:91CE, JSLs at $01:8535):
 * build it again from P2's camera into the same buffer, keep that, and put
 * P1's buffer and cameras back. The buffer is uploaded at the next NMI, so
 * the view drawn at the end of a frame uses the copy of the frame before. */
#define SPR_LEN  0x220                      /* $7E:FA80-$7E:FC9F */
static const uint16_t k_b2cam[6] = { 0x1AF1, 0x1AF5, 0x1DB5, 0x1DB9, 0x1DBC, 0x1DBE };
static uint8_t s_spr1[SPR_LEN], s_spr2[2][SPR_LEN], s_b2ram[0x10 + 4];
static uint16_t s_b2cam[6];
static int s_spr2_n[2], s_spr2_cur;
static int s_spr2_d[2][2];                  /* camera difference (P2 - P1) each build used */
static int s_spr2_pend[2];
static int s_spr2_sx[2], s_spr2_sxp;         /* P2's x in her view each build used */
static int s_spr2_c[2][2], s_spr2_cp[2];    /* P2's screen origin ($1DB5/$1DB9) each build used */
static void on_build_done(CpuState *c, uint32_t pc)
{
    (void)c; (void)pc;
    if (s_build2) {
        int k = s_spr2_cur ^ 1;
        memcpy(s_spr2[k], g_ram + OAM_BUF, SPR_LEN);
        s_spr2_n[k] = 1; s_spr2_cur = k;
        s_spr2_d[k][0] = s_spr2_pend[0]; s_spr2_d[k][1] = s_spr2_pend[1];
        s_spr2_sx[k] = s_spr2_sxp;
        s_spr2_c[k][0] = s_spr2_cp[0]; s_spr2_c[k][1] = s_spr2_cp[1];
        memcpy(g_ram + OAM_BUF, s_spr1, SPR_LEN);
        memcpy(g_ram + 0x0400, s_b2ram, 0x10);
        memcpy(g_ram + 0x0046, s_b2ram + 0x10, 4);
        for (int i = 0; i < 6; i++) wr16(k_b2cam[i], s_b2cam[i]);
        s_build2 = 0;
        fp_end(FP_BUILD2, 1);
        return;
    }
    if (!s_split || !s_split_view || !cam2_on()) { s_spr2_n[0] = s_spr2_n[1] = 0; return; }   /* one view: no second build */
    static int last_frame = -1;            /* once a frame (the hook can fire again here) */
    if (last_frame == snes_frame_counter) return;
    last_frame = snes_frame_counter;
    memcpy(s_spr1, g_ram + OAM_BUF, SPR_LEN);
    memcpy(s_b2ram, g_ram + 0x0400, 0x10);
    memcpy(s_b2ram + 0x10, g_ram + 0x0046, 4);
    for (int i = 0; i < 6; i++) s_b2cam[i] = rd16(k_b2cam[i]);
    int cx, cy;
    cam2_pos(&cx, &cy);
    int dx = cx - s_b2cam[0], dy = cy - s_b2cam[1];
    s_spr2_pend[0] = dx; s_spr2_pend[1] = dy;
    s_spr2_cp[0] = (uint16_t)(s_b2cam[2] + dx); s_spr2_cp[1] = (uint16_t)(s_b2cam[3] + dy);
    s_spr2_sxp = (int16_t)(rd16(CO_REC + 0x0C) - (uint16_t)(s_b2cam[2] + dx));
    for (int i = 0; i < 6; i++) wr16(k_b2cam[i], (uint16_t)(s_b2cam[i] + ((i & 1) ? dy : dx)));
    /* $01:91A6, the buffer's reset */
    wr16(0x040D, 0); wr16(0x0408, 0); wr16(0x040A, 0);
    wr16(0x0048, 8); wr16(0x0046, 0);
    memset(g_ram + 0xFC80, 0, 0x20);
    wr16(0x0403, 0x0080);
    s_build2 = 1;
    fp_begin(FP_BUILD2);
    redirect(0x018535);
}

/* $01:9193, the sprite build's "not on screen" branch (clears +$08 bit
 * $4000; the object code kills an object without it, $03:91E1 etc.): the
 * build for P2's view only adds to what P1's view found on screen. */
static void on_offscreen(CpuState *c, uint32_t pc) { (void)c; (void)pc; if (s_build2) redirect(0x01919A); }

/* A changed block (broken, collected) is put in the block map ($7F) and its
 * metatile queued for VRAM: $01:AB71 / $01:ABA5 add an entry at $1EBF + X
 * (count $1F5F, NMI $00:873D) with the tilemap address from $01:C091 of the
 * world position $1A/$1C, never checking the screen. The 64x32 tilemap only
 * holds the part around P1's camera, so a block P2 changes far away (her
 * half of the split) wraps onto columns or rows P1 sees: garbage in
 * Mickey's view. At the STA $1F5F ($01:ABA1 / $01:ABE3, A = X + 10) the
 * entry is dropped when the block is outside the part P1's streaming
 * keeps; the map has it, so the streaming and P2's view draw it. */
static void on_blk_queue(CpuState *c, uint32_t pc)
{
    (void)pc;
    if (!s_coop_on) return;
    int e = MickeyWsExtra();
    int cx = rd16(0x1AF1), cy = rd16(0x1AF5);
    int x = (int16_t)rd16(0x001A) & ~15, y = (int16_t)rd16(0x001C) & ~15;
    int xl = cx - e - 32, xh = cx + 256 + e + 32, yl = cy - 16, yh = cy + 240;
    if (xh - xl > 512) xh = xl + 512;
    if (x + 16 > xl && x < xh && y + 16 > yl && y < yh) return;
    c->A = (uint16_t)(c->X & 0xFFFF);      /* count unchanged: entry dropped */
}

static int s_v2sx_pend;
void MickeyCoopView2Render(void)
{
    if (s_split_view && mid_pass()) return;   /* lag frame mid-pass: keep last frame's views */
    s_v2ok = 0;
    s_v1ok = 0;
    if (!s_split || !s_split_view || !cam2_on() || !in_view(0) || !g_ppu || !g_snes || !g_snes->dma) return;
    int e = g_ppu->extraLeftRight, fw = 256 + 2 * e, fh = 224;
    if (fw > 1024) return;
    if (!s_v2buf) s_v2buf = (uint32_t *)calloc((size_t)1024 * 240, 4);
    if (!s_v2buf) return;
    if (!s_v1buf) s_v1buf = (uint32_t *)calloc((size_t)1024 * 240, 4);
    if (!s_v1buf) return;
    int cx, cy;
    cam2_pos(&cx, &cy);
    int c1x = rd16(0x1AF1), c1y = rd16(0x1AF5);
    int dx = cx - c1x, dy = cy - c1y;
    /* What the PPU shows now (scroll and OAM) was set at the last NMI from
     * the frame before's cameras, and P2's sprites were built with that
     * frame's difference: shift the layers by the same one, or every pixel
     * P1's camera moved in a frame shows up as jitter in P2's view. */
    {
        int prev = s_spr2_cur ^ 1;
        int sx2 = s_split_b - dx;
        if (s_spr2_n[prev]) { dx = s_spr2_d[prev][0]; dy = s_spr2_d[prev][1]; sx2 = s_spr2_sx[prev]; }
        s_v2sx_pend = sx2;
    }

    static Ppu save;
    static uint8_t dsave[sizeof(Dma)];
    memcpy(&save, g_ppu, sizeof(Ppu));
    memcpy(dsave, g_snes->dma, sizeof(Dma));
    s_v2mask = g_snes_ppu_dbg_layer_mask;

    /* P1's view again, without the HUD (BG3 and the HUD faces) */
    static PpuExtraObject xo1[64];
    size_t n1 = 0;
    for (size_t i = 0; i < g_ppu->extraObjectCount && n1 < 64; i++)
        if (!MickeyCoopSkinIsHud(&g_ppu->extraObjects[i])) xo1[n1++] = g_ppu->extraObjects[i];
    g_ppu->extraObjects = n1 ? xo1 : NULL;
    g_ppu->extraObjectCount = n1;
    PpuBeginDrawing(g_ppu, (uint8_t *)s_v1buf, (size_t)fw * 4, save.renderFlags);
    v2_hud_mask(0);
    snes_beam_frame_driver_draw_ppu_frame_observed(v1_observer, NULL);
    memcpy(g_ppu, &save, sizeof(Ppu));
    memcpy(g_snes->dma, dsave, sizeof(Dma));

    /* the scrolling layers: tiles around P2's camera, scroll deltas */
    for (int l = 0; l < 2; l++) {
        uint32_t layer = 0x1AB6u + (uint32_t)l * 0x156u;
        s_v2bg[l] = -1;
        if (!g_ram[layer + 0x4F]) continue;
        uint16_t vbase = rd16(layer + 0x2E);
        for (int i = 0; i < 4; i++)
            if (((g_ppu->bgXsc[i] & 0xFC) << 8) == vbase) s_v2bg[l] = i;
        if (s_v2bg[l] < 0) continue;
        int lcx = rd16(layer + 0x3B), lcy = rd16(layer + 0x3F);
        int ldx = c1x ? (int)((long)dx * lcx / c1x) : dx;   /* parallax ratio */
        int ldy = c1y ? (int)((long)dy * lcy / c1y) : dy;
        if (l != 0) {
            /* The far layer's scroll comes from a raster table the game
             * builds with this frame's camera (the near layer's register is
             * from the frame before's): P2's own parallax position from her
             * camera now, minus P1's. The ratio rounded to 1/256, so the
             * layer's whole-pixel camera does not make it wobble. */
            int rx = c1x ? (int)(((long)lcx * 256 + c1x / 2) / c1x) : 256;
            int ry = c1y ? (int)(((long)lcy * 256 + c1y / 2) / c1y) : 256;
            ldx = (int)(((long)cx * rx) >> 8) - lcx;
            ldy = (int)(((long)cy * ry) >> 8) - lcy;
        }
        if (l == 0) { ldx = dx; ldy = dy; }
        s_v2dh[l] = ldx; s_v2dv[l] = ldy;
        int base = v2_base_blk(layer, lcx, lcy);
        int x0 = ((lcx + ldx - e - 16) & ~7), x1 = lcx + ldx + 256 + e + 16;
        int y0 = ((lcy + ldy - 8) & ~7), y1 = lcy + ldy + 232;
        for (int py = y0; py < y1; py += 8)
            for (int px = x0; px < x1; px += 8) {
                if (py < 0) continue;
                int tx = (px >> 3) & 63, ty = py >> 3;
                uint16_t a = (uint16_t)(vbase + (ty & 31) * 32 + (tx & 31) + ((tx & 32) ? 0x400 : 0));
                g_ppu->vram[a & 0x7FFF] = v2_tile(layer, base, px, py);
            }
    }
    for (int i = 0; i < 4; i++) s_v2wrh[i] = s_v2wrv[i] = -1;

    /* sprites: the game's own build from P2's camera (on_build_done), the
     * frame before's copy (what the OAM holds now); else P1's moved */
    int prev = s_spr2_cur ^ 1;
    if (s_spr2_n[prev]) {
        memcpy(g_ppu->oam, s_spr2[prev], 0x200);
        memcpy(g_ppu->highOam, s_spr2[prev] + 0x200, 0x20);
    } else for (int sl = 0; sl < 128; sl++) {
        uint16_t pos = g_ppu->oam[sl * 2];
        int sh = (sl & 3) * 2;
        uint8_t *hi = &g_ppu->highOam[sl >> 2];
        int x = (pos & 0xFF) | ((*hi >> sh) & 1) << 8, y = pos >> 8;
        if (x >= 256) x -= 512;
        if (y >= 0xE0) continue;                      /* hidden */
        int nx = x - dx, ny = y - dy;
        if (nx < -64 || nx > 255 || ny < -32 || ny >= 0xE0) { g_ppu->oam[sl * 2] = (uint16_t)((pos & 0xFF) | 0xF000); continue; }
        g_ppu->oam[sl * 2] = (uint16_t)((nx & 0xFF) | (ny & 0xFF) << 8);
        *hi = (uint8_t)((*hi & ~(1 << sh)) | ((nx >> 8) & 1) << sh);
    }
    static PpuExtraObject xo[64];
    size_t nxo = g_ppu->extraObjectCount < 64 ? g_ppu->extraObjectCount : 64;
    for (size_t i = 0; i < nxo; i++) {
        xo[i] = g_ppu->extraObjects[i];
        int scx, scy;
        if (s_spr2_n[prev] && MickeyCoopSkinP2Cam(&xo[i], &scx, &scy)) {
            /* P2's body: from the camera it was latched with to the one
             * this view's build used (P1's may have moved in between) */
            xo[i].x += (int16_t)(scx - s_spr2_c[prev][0]);
            xo[i].y += (int16_t)(scy - s_spr2_c[prev][1]);
        } else if (!MickeyCoopSkinIsHud(&xo[i])) { xo[i].x -= dx; xo[i].y -= dy; }
        else xo[i].y = -1000;                         /* the HUD faces: not in this view */
    }
    g_ppu->extraObjects = nxo ? xo : NULL;
    g_ppu->extraObjectCount = nxo;

    PpuBeginDrawing(g_ppu, (uint8_t *)s_v2buf, (size_t)fw * 4, save.renderFlags);
    v2_scroll();
    v2_hud_mask(0);
    snes_beam_frame_driver_draw_ppu_frame_observed(v2_observer, NULL);
    g_snes_ppu_dbg_layer_mask = s_v2mask;

    memcpy(g_ppu, &save, sizeof(Ppu));
    memcpy(g_snes->dma, dsave, sizeof(Dma));
    (void)fh;
    s_v1ok = 1; s_v1cx = c1x; s_v1cy = c1y;
    s_v2ok = 1; s_v2w = fw; s_v2dx = dx; s_v2dy = dy; s_v2sx = s_v2sx_pend;
}

#define GRAB_TYPE  0x5C
static signed char s_grab_p[32] = { -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
                                    -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1 };
static int s_grab_n = -1;              /* the fish whose turn is running */
static int s_turn_p = -1;              /* player the current object's turn saw (-1: not chosen) */
static uint32_t s_obj_free;            /* free slots when the current object's turn began */
static int s_obj_owner;


static void on_slot_start(CpuState *cpu, uint32_t pc24)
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
        if (run2) {                         /* P2's hook had its turn: swap back */
            run2 = 0;
            memcpy(g_ram + 0x02D0, g_ram + CO_EPAD, 10);
            swap_p2_context();
            return;
        }
        if (g_ram[CO_ACTIVE] && !g_ram[CO_INP2] && !g_ram[CO_ESWAP] && g_ram[CO_HOOK2]) {
            swap_p2_context();
            memcpy(g_ram + CO_EPAD, g_ram + 0x02D0, 10);
            select_pad2();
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

/* Springy branch (type $2B, $03:A62A): its turn sees one player, the
 * nearest, and only that one is tested for standing on it ($03:A66E: sets
 * $198D, the bounce). With both on it, or one stepping on while the other
 * rides, the other lost it and fell. After its turn the stand test runs
 * once more for the other player, in his context: JSR $A66E made by hand,
 * returning to $03:9139 (this hook again, which puts the context back). */
#define RIDE_TYPE  0x2B
static int s_ride2;                    /* 0 none, 1 P1's extra test, 2 P2's */
static void on_slot_end(CpuState *cpu, uint32_t pc24)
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
    if (!g_ram[d] || g_ram[d + 6] != RIDE_TYPE) return;
    if (!g_ram[CO_ACTIVE] || g_ram[CO_INP2] || g_ram[CO_ESWAP] || g_ram[CO_EV]) return;
    int o = 1 - used;
    if (!alive(o) || dist(o ? CO_REC : REC, g_ram + d) > 0x80) return;
    if (o) swap_p2_context();
    if (g_ram[0x04AF] & 0x80) { if (o) swap_p2_context(); return; }   /* as $03:A62F */
    uint16_t sp = cpu->S;                  /* JSR $A66E from $9136: RTS lands on $9139 */
    g_ram[sp] = 0x91; g_ram[(uint16_t)(sp - 1)] = 0x38;
    cpu->S = (uint16_t)(sp - 2);
    cpu->P |= 0x30; cpu->m_flag = cpu->x_flag = 1;   /* $A66E runs 8-bit (SEP #$30) */
    cpu->X &= 0xFF; cpu->Y &= 0xFF;
    s_ride2 = o ? 2 : 1;
    redirect(0x03A66E);
}

static int s_cam_hold;
static uint16_t s_hold_cam[2];
static void on_cam_in(CpuState *c, uint32_t pc)
{
    (void)c; (void)pc;
    if (!s_coop_on || !g_ram[CO_ACTIVE]) return;
    memcpy(g_ram + CO_CAM + 5, g_ram + 0x1AF1, 2);  /* camera before the update */
    int a0 = alive(0), a1 = alive(1);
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
static int s_push = 0;
static void on_bump(CpuState *c, uint32_t pc)
{
    (void)c; (void)pc;
    if (s_coop_on && !s_push) redirect(0x01EAF7);   /* the RTL after it */
}

static void on_cam_out(CpuState *c, uint32_t pc)
{
    (void)c;
    if (s_cam_hold) {                      /* the camera as it was before the update */
        wr16(0x1AF1, s_hold_cam[0]); wr16(0x1AF5, s_hold_cam[1]);
        return;
    }
    /* Split, a camera lock (boss / mid-boss) ahead: only P1's camera sets it
     * off, so it does not move on while P2 is off P1's screen. P1 is held at
     * his screen's edge until she catches up; both start the fight together. */
    if (s_split && s_in_level && alive(0) && alive(1) && !g_ram[0x1D8D] && lock_pending()) {
        int e = MickeyWsExtra(), old = rd16(CO_CAM + 5), x2 = rd16(CO_REC + 0x0C);
        if (x2 < old + 16 - e || x2 > old + 240 + e) {
            if ((int)rd16(0x1AF1) > old) wr16(0x1AF1, (uint16_t)old);
        }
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

/* $02BB: the game's opening drop from the sky was shown. The entrance
 * ($01:C7DB) drops the player at 1-1 while it is 0 and sets it ($01:C85F);
 * with it set he walks in from the left ($01:C7F1). P2's pass runs first,
 * so she would take the drop and leave P1 the walk-in: her pass leaves it
 * as it found it. Same for $0340 (the area was entered from below, the
 * beanstalk: $01:C782 skips the walk-in and he drops; $01:C851 clears it):
 * her clone, made on the area's first frame, would take it and leave P1 the
 * walk-in to the right. */
#define INTRO_SEEN 0x02BBu
#define ENTRY_DROP 0x0340u
#define DROP_AHEAD 0x20          /* she lands this far right of him, not on him */
static uint8_t s_intro_seen, s_entry_drop;

static void coop_pre(CpuState *cpu, uint32_t pc24)
{
    (void)cpu; (void)pc24;
    uint8_t p1_state = g_ram[REC];
    if (g_ram[CO_ESWAP]) { g_ram[CO_ESWAP] = 0; memcpy(g_ram + 0x02D0, g_ram + CO_EPAD, 10); swap_p2_context(); }
    if (p1_state == 0) {               /* no player (level loading): drop P2 */
        g_ram[CO_ACTIVE] = 0;
        death_reset();
    } else if (!g_ram[CO_ACTIVE] && g_ram[0x0288] && !g_ram[CO_L2RESET] && g_ram[CO_PINIT] &&
               g_ram[CO_LIVES2] >= 0x80) {
        /* P2 is game over: she stays out until a continue or a new game */
    } else if (!g_ram[CO_ACTIVE] && g_ram[0x0288]) {  /* first frame in a 2P level: clone P1 */
        if (!g_ram[CO_PINIT] || g_ram[CO_L2RESET]) {
            g_ram[CO_LIVES2] = g_ram[LIVES] < 0x80 ? g_ram[LIVES] : 2;
            g_ram[CO_L2RESET] = 0;
        }
        death_reset();
        g_ram[CO_INV2] = 0;
        copy_globals_to_p2();
        /* not mid-hit: no hit / invincibility bits, no hurt state */
        g_ram[CO_REC + 0x08] &= (uint8_t)~0x90;
        g_ram[CO_REC + 0x08] |= 0x08;
        g_ram[CO_G2 + 0x10 + 7] = 0;     /* $1957 */
        g_ram[CO_G2 + 0x70] = 0;         /* $0344 */
        memcpy(g_ram + CO_REC, g_ram + REC, REC_LEN);
        uint16_t x = rd16(CO_REC + 0x0C);
        wr16(CO_REC + 0x0C, x > 0x30 ? (uint16_t)(x - 0x18) : (uint16_t)(x + 0x18));
        g_ram[CO_ACTIVE] = 1;
        /* Status: P1's, refilled; P2 keeps his costume between levels. The
         * clone wears P1's costume, so $02B4 stays P1's and a different
         * P2 costume transforms him on the first pass. */
        uint8_t own = g_ram[CO_PSTATE + 3];
        memcpy(g_ram + CO_PSTATE, g_ram + PSTATE, PSTATE_LEN);
        g_ram[CO_PSTATE + 1] = g_ram[CO_PSTATE + 0];
        if (g_ram[CO_PINIT] && (own == 0 || g_ram[OWNED + (own & 3)])) g_ram[CO_PSTATE + 3] = own;
        g_ram[CO_PINIT] = 1;
        g_ram[CO_PICK2] = 0;
        memset(g_ram + CO_HOOK2, 0, REC_LEN);  /* her hook: not out */
        fprintf(stderr, "coop: P2 spawned at x=%04X, lives %d/%d\n", rd16(CO_REC + 0x0C), g_ram[LIVES], g_ram[CO_LIVES2]);
        if (g_ram[LIVES] >= 0x80) {           /* P1 is game over: he sits out, hidden */
            pl(0)[PL_PHASE] = PH_OUT;
            pl(0)[PL_PARKED] = 1;
            wr16(REC + 0x03, 0xE1A0);
            g_ram[REC + 0x05] = 0x06;
            g_ram[REC + 0x08] = (uint8_t)((g_ram[REC + 0x08] & ~0x08) | 0x10);
        }
    }
    ev_frame();
    if (g_ram[CO_ACTIVE]) {
        death_frame();
        lr_balloon();
        /* $01:8471 for P2: last frame's position ($197D-$1982) */
        memcpy(g_ram + CO_G2 + 0x10 + 0x2D, g_ram + CO_REC + 0x0B, 4);
        memcpy(g_ram + CO_G2 + 0x10 + 0x31, g_ram + CO_REC + 0x0F, 2);
        if (g_ram[CO_GRACE]) g_ram[CO_GRACE]--;
        /* recent activity (decaying sum of movement), split_far's vertical rule */
        for (int p = 0; p < 2; p++) {
            uint32_t r = p ? CO_REC : REC;
            int dx = rd16(r + 0x0C) - rd16(CO_PREV + p * 4), dy = rd16(r + 0x0F) - rd16(CO_PREV + p * 4 + 2);
            int m = (dx < 0 ? -dx : dx) + (dy < 0 ? -dy : dy);
            if (m > 8) m = 8;                              /* teleports (spawn, doors) */
            int act = rd16(CO_PREV + 8 + p * 2);
            wr16(CO_PREV + 8 + p * 2, (uint16_t)(act - act / 16 + m * 16));
        }
        wr16(CO_PREV + 0, rd16(REC + 0x0C)); wr16(CO_PREV + 2, rd16(REC + 0x0F));
        wr16(CO_PREV + 4, rd16(CO_REC + 0x0C)); wr16(CO_PREV + 6, rd16(CO_REC + 0x0F));
    }
    memcpy(g_ram + CO_PAD, g_ram + 0x02D0, 10);
    memcpy(g_ram + CO_GFXQ, g_ram + GFXQ, GFXQ_LEN);
    swap_record();
    swap_pstate();
    { uint8_t t = g_ram[INVULN]; g_ram[INVULN] = g_ram[CO_INV2]; g_ram[CO_INV2] = t; }
    swap_lives();
    if (g_ram[CO_ACTIVE]) { swap_globals(); swap_hook(); }
    g_ram[CO_INP2] = 1;
    fp_begin(FP_P2);
    if (!g_ram[CO_ACTIVE]) g_ram[REC] = 0;  /* empty slot: loop skips it */
    select_pad2();
    s_intro_seen = g_ram[INTRO_SEEN];
    s_entry_drop = g_ram[ENTRY_DROP];
    if (g_ram[CO_ACTIVE] && !pl(1)[PL_PARKED] && !g_ram[CO_EV]) p2_costume_select();
    if (s_trace) memcpy(s_shadow, g_ram, sizeof s_shadow);
}

static void coop_post(CpuState *cpu, uint32_t pc24)
{
    (void)cpu; (void)pc24;
    if (s_trace && g_ram[CO_ACTIVE]) {
        static uint8_t seen[0x2000];
        for (uint32_t a = 0x0300; a < 0x2000; a++) {
            if (a >= REC && a < REC + REC_LEN) continue;
            if (g_ram[a] != s_shadow[a] && !seen[a]) {
                seen[a] = 1;
                fprintf(stderr, "coop-trace: P2 pass wrote $%04X %02X->%02X\n", a, s_shadow[a], g_ram[a]);
            }
        }
    }
    if (!g_ram[CO_ACTIVE]) g_ram[REC] = 0;
    g_ram[CO_INP2] = 0;
    fp_end(FP_P2, 0);
    if (g_ram[CO_ACTIVE]) { swap_globals(); swap_hook(); }
    { uint8_t t = g_ram[INVULN]; g_ram[INVULN] = g_ram[CO_INV2]; g_ram[CO_INV2] = t; }
    swap_lives();
    swap_record();
    swap_pstate();
    memcpy(g_ram + 0x02D0, g_ram + CO_PAD, 10);
    /* her pass just made the opening drop, on his spot: move her ahead */
    if (g_ram[CO_ACTIVE] && !s_intro_seen && g_ram[INTRO_SEEN])
        wr16(CO_REC + 0x0C, (uint16_t)(rd16(CO_REC + 0x0C) + DROP_AHEAD));
    g_ram[INTRO_SEEN] = s_intro_seen;
    g_ram[ENTRY_DROP] = s_entry_drop;
    /* VRAM upload queue: $040F count, 8-byte entries at $0410 {vram word,
     * src16, bank, size16, vmain} ($00:83C9). Drop what P2's pass queued for
     * the player tiles (VRAM words $6000-$61FF, P1's), keep the rest (the
     * graphics of an object she picks up, etc.). */
    if (!gfxq_drop_player(g_ram[CO_GFXQ])) memcpy(g_ram + GFXQ, g_ram + CO_GFXQ, GFXQ_LEN);
}

static int s_p2_palette = -1;          /* MQ_COOP_P2_PAL=0..7 tints P2 */

int  MickeyCoopSkinLoad(const char *dir);                    /* coop_skin.c */
int  MickeyCoopSkinActive(void);
int  MickeyCoopSkinFaceSheet(void);
void MickeyCoopSkinLatch(int valid, int sx, int sy, int left, int state, int frame, int costume, int slot, int blink);
void MickeyCoopSkinCam(int cx, int cy);
void MickeyCoopSkinHud(int on, int face, int face_x, int grey);
void MickeyCoopSkinPrio(int prio);

/* $01:920A: P1's body is drawn from here to $01:921F (coop_draw): note where
 * his sprites start in the buffer, so she can take their priority. */
static uint16_t s_p1_oam0;
static int s_p1_prio = -1;
static void on_p1_draw(CpuState *cpu, uint32_t pc24)
{
    (void)pc24;
    if (g_ram[CO_DRAWING]) return;
    s_p1_oam0 = (uint16_t)cpu->X;
    /* P2's view: the body is drawn without the build's on-screen test, and
     * the sprite X is 9 bits, so a P1 far off her camera wrapped back into
     * her view (a ghost Mickey). Skip him when he is off her screen. */
    if (s_build2) {
        int e = MickeyWsExtra();
        int sx = (int16_t)(rd16(REC + 0x0C) - rd16(0x1DB5));
        int sy = (int16_t)(rd16(REC + 0x0F) - rd16(0x1DB9));
        if (sx < -e - 48 || sx > 256 + e + 48 || sy < -48 || sy > 224 + 64)
            redirect(0x01921F);
    }
}

static void coop_draw(CpuState *cpu, uint32_t pc24)
{
    (void)pc24;
    if (MickeyCoopSkinActive()) {
        /* Native skin: P2 skips the game's sprites; latch what to draw.
         * $1DB5/$1DB9 = camera origin the object drawer subtracts. */
        int valid = g_ram[CO_ACTIVE] && g_ram[CO_REC] != 0 && (g_ram[CO_REC + 0x08] & 0x08);
        int sx = (int16_t)(rd16(CO_REC + 0x0C) - rd16(0x1DB5));
        int sy = (int16_t)(rd16(CO_REC + 0x0F) - rd16(0x1DB9));
        if (!s_in_level)               /* game over etc.: stand beside P1, not on him */
            sx += 40 + (int16_t)(rd16(REC + 0x0C) - rd16(CO_REC + 0x0C));
        if (s_snd_trace > 2) fprintf(stderr, "draw lvl=%d sx=%d p1x=%04X p2x=%04X cam=%04X\n", s_in_level, sx, rd16(REC + 0x0C), rd16(CO_REC + 0x0C), rd16(0x1DB5));
        int left = g_ram[CO_REC + 0x15] & 1;
        /* Anchor on the frame Mickey would draw: metasprite at +$22 (DB=$7E):
         * count byte, then 8-byte pieces {x right, x left, y, attr}; attr
         * bit 12 = large (16x16, OBSEL=3) else 8x8. Use the pieces' bottom
         * (feet) and horizontal centre, so the skin follows the real body. */
        uint16_t ms = rd16(CO_REC + 0x22);
        unsigned n = valid ? g_ram[ms] : 0;
        if (n && n <= 64) {
            int x0 = 1 << 20, x1 = -(1 << 20), y1 = -(1 << 20);
            for (unsigned i = 0; i < n; i++) {
                uint16_t e = (uint16_t)(ms + 1 + i * 8);
                int px = (int16_t)rd16((uint16_t)(e + (left ? 2 : 0)));
                int py = (int16_t)rd16((uint16_t)(e + 4));
                int sz = (rd16((uint16_t)(e + 6)) & 0x1000) ? 16 : 8;
                if (px < x0) x0 = px;
                if (px + sz > x1) x1 = px + sz;
                if (py + sz > y1) y1 = py + sz;
            }
            sx += (x0 + x1) / 2;
            sy += y1;
        }
        /* Costume from the record's metasprite set base (+$31): Mickey's four
         * sets sit back to back at $7E:2000 (normal 91, magician 48,
         * firefighter 45, climber 96 frames). Fall back to $02B3. */
        int costume = g_ram[CO_PSTATE + 3] & 3;
        static const uint16_t set_base[4] = { 0x0000, 0x1771, 0x2461, 0x3130 };
        for (int c = 0; c < 4; c++) if (rd16(CO_REC + 0x31) == set_base[c]) costume = c;
        /* Z-order: sit in the sprite buffer where her own sprites would have
         * been drawn (cpu->X), so what the game draws later (held items) is
         * behind her and what it drew earlier (doors) is in front. */
        int slot = (int)(cpu->X >> 2) & 0x7F;
        int blink = g_ram[CO_INV2] != 0 && !g_ram[CO_INP2];      /* her $033F, blinking */
        /* his last body sprite; none this frame (blinking, hidden): keep the last one */
        if (!s_build2 && cpu->X > s_p1_oam0 && cpu->X <= 0x200) s_p1_prio = (g_ram[OAM_BUF + cpu->X - 4 + 3] >> 4) & 3;
        if (s_build2) return;                          /* P2's view: she is latched already */
        MickeyCoopSkinPrio(s_p1_prio);
        MickeyCoopSkinCam(rd16(0x1DB5), rd16(0x1DB9));
        MickeyCoopSkinLatch(valid, sx, sy, left, g_ram[CO_REC + 0x2D], g_ram[CO_REC + 0x27], costume, slot, blink);
        return;
    }
    if (!g_ram[CO_ACTIVE]) return;
    if (!g_ram[CO_DRAWING]) {
        swap_record();
        g_ram[CO_DRAWING] = 1;
        wr16(CO_OAM0, cpu->X);
        interp_bridge_pre_opcode_redirect(DRAW_PC);
        return;
    }
    swap_record();
    g_ram[CO_DRAWING] = 0;
    if (s_p2_palette >= 0) {
        for (uint32_t i = rd16(CO_OAM0); i < cpu->X && i < 0x200; i += 4) {
            uint8_t *attr = &g_ram[OAM_BUF + i + 3];
            *attr = (uint8_t)((*attr & ~0x0E) | (s_p2_palette << 1));
        }
    }
}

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
static int s_coop_on;
static int s_hud_mirror = 1;                /* option "hud": P1's block mirrored (default) */
#define HUD(row, col) (0xD800u + (row) * 0x40u + (col) * 2u)
static uint16_t hud_rd(int r, int c) { return rd16(HUD(r, c)); }
static int hud_wr(int r, int c, uint16_t v) { if (hud_rd(r, c) == v) return 0; wr16(HUD(r, c), v); return 1; }

#define BLANK      0x0020u
#define ICON_GREY  0x3000u                   /* palette 4 */
/* Costume icons: top-left tile (row below = +$10) and colour palette.
 * 0 normal = Mickey's face, 1 magician, 2 firefighter, 3 climber. */
static const uint16_t kIcon[4] = { 0x206C, 0x3480, 0x2482, 0x2084 };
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

int MickeyCoinsUncapped(void);               /* coins.c */

static void put_coins(uint16_t (*g)[32])
{
    g[0][15] = 0x206E; g[0][16] = 0x206F;
    g[1][15] = 0x207E; g[1][16] = 0x207F;
    int v = g_ram[0x02A8] * 100 + g_ram[0x02A9] * 10 + g_ram[0x02AA];
    if (MickeyCoinsUncapped() && g_ram[0x1F8F0] <= 99) v += g_ram[0x1F8F0] * 1000;
    char d[8];                               /* centred under the icon, pink like the stock count */
    int n = snprintf(d, sizeof d, "%d", v);
    for (int i = 0, c = 16 - (n + 1) / 2; i < n; i++) g[2][c + i] = (uint16_t)(0x2800 + d[i] - '0');
}

void MickeyCoopBalloon(int idx, int on, int sx, int sy, int blink);   /* coop_skin.c */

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
void MickeyCoopMapLatch(int on, int x, int y, int pose, int flip, int costume);   /* coop_skin.c */
typedef struct { int16_t x, y; uint8_t tile, flags; } MapPiece;   /* flags: OAM attr flips | 1 = 16x16 */
#define MAP_PIECES 8
void MickeyCoopMapPieces(int n, const MapPiece *p);
#define MAP_RING   (CO_G2 + 0xC0)
#define MAP_IDX    (CO_G2 + 0xB0)
#define MAP_ON     (CO_G2 + 0xB1)
#define TRAIL      12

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
void MickeyCoopAir(int idx, int on, int x, int y, int n, int dir, int blink);   /* coop_skin.c */
int MickeyCoopHudP1Col(void);
#define AIR_STEP 30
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

int MickeyCoopEnabled(void) { return s_coop_on; }

#define COOP_PKG "mq.coop"

/* The ROM patch has to land before SnesInit copies the image, which is earlier
 * than plugin activation. The mod plan is already committed by then, so
 * MickeyCoopOnRomLoaded asks the runtime directly. The plugin is registered so
 * the package resolves only on a build that has this code. */
static void coop_activated(void)
{
    if (!s_coop_on) fprintf(stderr, "coop: mod enabled but co-op is off (MQ_COOP=0 or ROM patch refused)\n");
}
SNES_MOD_CONSTRUCTOR(register_coop_mod) { snes_mod_register_activation_plugin(COOP_PKG, coop_activated); }

static int coop_wanted(void)
{
    const char *v = getenv("MQ_COOP");
    if (v && *v) return v[0] == '1';
    return snes_mod_runtime_feature_enabled_c(COOP_PKG, "coop");
}

static void load_skin(void)
{
    const char *env = getenv("MQ_COOP_SKIN");
    if (env && *env) { MickeyCoopSkinLoad(env); return; }
    char skin[64], root[1024], dir[1200];
    if (!snes_mod_runtime_feature_option_value_c(COOP_PKG, "coop", "skin", skin, sizeof skin)) return;
    if (!strcmp(skin, "none")) return;
    if (!snes_mod_runtime_package_root_c(COOP_PKG, NULL, root, sizeof root)) return;
    snprintf(dir, sizeof dir, "%s/skins/%s", root, skin);
    MickeyCoopSkinLoad(dir);
}

void MickeyCoopOnRomLoaded(uint8_t *rom, size_t size)
{
    if (!coop_wanted() || size < 0x40000) return;
    const char *t = getenv("MQ_COOP_TRACE");
    s_trace = t && t[0] == '1';

    const size_t hook_at = 0x01 * 0x8000 + (0x84E4 - 0x8000);
    const size_t stub_at = 0x06 * 0x8000 + (0xE170 - 0x8000);
    static const uint8_t expect[] = { 0x22, 0x00, 0x91, 0x03 };
    if (memcmp(rom + hook_at, expect, 4) != 0) { fprintf(stderr, "coop: unexpected code at $01:84E4\n"); return; }
    for (int i = 0; i < 0x20; i++)
        if (rom[stub_at + i] != 0xFF) { fprintf(stderr, "coop: stub space in use\n"); return; }

    static const uint8_t stub[] = {
        /* E170 */ 0xEA,                         /* NOP  (pre hook)   */
        /* E171 */ 0x22, 0x80, 0xE1, 0x06,       /* JSL $06:E180      */
        /* E175 */ 0xEA,                         /* NOP  (post hook)  */
        /* E176 */ 0x5C, 0x00, 0x91, 0x03,       /* JML $03:9100      */
        /* E17A */ 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
        /* E180 */ 0x0B,                         /* PHD               */
        /* E181 */ 0xE2, 0x20,                   /* SEP #$20          */
        /* E183 */ 0xA9, 0x01, 0x8D, 0x86, 0x02, /* LDA #1 : STA $0286 */
        /* E188 */ 0x9C, 0x87, 0x02,             /* STZ $0287         */
        /* E18B */ 0x5C, 0x09, 0x91, 0x03,       /* JML $03:9109      */
    };
    memcpy(rom + stub_at, stub, sizeof stub);
    /* $06:E1A0  BRK #$00 : BRA $E1A0   parked player (death / balloon) */
    static const uint8_t park[] = { 0x00, 0x00, 0x80, 0xFC };
    const size_t park_at = 0x06 * 0x8000 + (0xE1A0 - 0x8000);
    for (int i = 0; i < 4; i++)
        if (rom[park_at + i] != 0xFF) { fprintf(stderr, "coop: park stub space in use\n"); return; }
    memcpy(rom + park_at, park, sizeof park);
    /* $06:E1A4  BRK #0 : SEP #$30 : JSL $01:9402 : BRA $E1A4   partner held during an event */
    static const uint8_t hold[] = { 0x00, 0x00, 0xE2, 0x30, 0x22, 0x02, 0x94, 0x01, 0x80, 0xF6 };
    for (size_t i = 0; i < sizeof hold; i++)
        if (rom[park_at + 4 + i] != 0xFF) { fprintf(stderr, "coop: hold stub space in use\n"); return; }
    memcpy(rom + park_at + 4, hold, sizeof hold);
    static const uint8_t hook[] = { 0x22, 0x70, 0xE1, 0x06 };   /* JSL $06:E170 */
    memcpy(rom + hook_at, hook, 4);

    s_coop_on = 1;
    interp_bridge_add_pre_opcode_hook(STUB_PC, coop_pre);
    interp_bridge_add_pre_opcode_hook(POST_PC, coop_post);
    interp_bridge_add_pre_opcode_hook(DRAWN_PC, coop_draw);
    interp_bridge_add_pre_opcode_hook(DRAW_PC, on_p1_draw);
    s_snd_trace = getenv("MQ_SND_TRACE") ? atoi(getenv("MQ_SND_TRACE")) : 0;
    interp_bridge_add_pre_opcode_hook(0x0197FFu, on_sound);
    interp_bridge_add_pre_opcode_hook(0x01ABA1u, on_blk_queue);
    interp_bridge_add_pre_opcode_hook(0x01ABE3u, on_blk_queue);
    interp_bridge_add_pre_opcode_hook(0x01BBE4u, on_pad_read);
    interp_bridge_add_pre_opcode_hook(0x01BC01u, on_pad_select);
    interp_bridge_add_pre_opcode_hook(0x03910Fu, on_slot_start);
    interp_bridge_add_pre_opcode_hook(0x039139u, on_slot_end);
    interp_bridge_add_pre_opcode_hook(DEATH_PC, on_death);
    interp_bridge_add_pre_opcode_hook(FREEZE_PC, on_freeze);
    interp_bridge_add_pre_opcode_hook(FADE_PC, on_fade);
    interp_bridge_add_pre_opcode_hook(SWAP_PC, on_swap);
    interp_bridge_add_pre_opcode_hook(0x01DF90u, on_lives_dec);
    interp_bridge_add_pre_opcode_hook(0x01DF93u, on_lives_dec);
    interp_bridge_add_pre_opcode_hook(0x01C996u, on_clear_swap);
    interp_bridge_add_pre_opcode_hook(0x00B4F2u, on_continue);
    interp_bridge_add_pre_opcode_hook(0x018154u, on_new_game);
    interp_bridge_add_pre_opcode_hook(0x0184FAu, on_hold);
    interp_bridge_add_pre_opcode_hook(0x01857Au, on_wall);
    interp_bridge_add_pre_opcode_hook(DOOR_CALL_PC, on_door_call);
    interp_bridge_add_pre_opcode_hook(DOOR_DONE_PC, on_door_done);
    interp_bridge_add_pre_opcode_hook(GAMEOVER_PC, on_gameover);
    interp_bridge_add_pre_opcode_hook(PIT_PC, on_pit);
    interp_bridge_add_pre_opcode_hook(BODYPAL_PC, on_body_pal);
    interp_bridge_add_pre_opcode_hook(FXLOAD_PC, on_fx_load);
    interp_bridge_add_pre_opcode_hook(0x0191CEu, on_build_start);
    interp_bridge_add_pre_opcode_hook(0x01927Au, on_obj_draw);
    interp_bridge_add_pre_opcode_hook(0x01927Du, on_obj_drawn);
    interp_bridge_add_pre_opcode_hook(0x01925Cu, on_build_end);
    interp_bridge_add_pre_opcode_hook(0x019226u, on_hook_drawn);
    fx_capture(rom, size);
    s_v2_romsz = size;
    interp_bridge_add_pre_opcode_hook(PARK_PC, on_parked);
    interp_bridge_add_pre_opcode_hook(CAM_IN_PC, on_cam_in);
    interp_bridge_add_pre_opcode_hook(0x01EAF3u, on_bump);
    {
        const char *pe = getenv("MQ_COOP_PUSH");
        char v[16];
        if (pe && *pe) s_push = pe[0] == '1';
        else if (snes_mod_runtime_feature_option_value_c(COOP_PKG, "coop", "push", v, sizeof v)) s_push = !strcmp(v, "on");
    }
    {
        const char *de = getenv("MQ_COOP_DIST");
        char v[16];
        if (de && *de) s_maxdist = s_maxdist_ws = atoi(de);
        else {
            if (snes_mod_runtime_feature_option_value_c(COOP_PKG, "coop", "maxdist", v, sizeof v)) s_maxdist = atoi(v);
            if (snes_mod_runtime_feature_option_value_c(COOP_PKG, "coop", "maxdist_ws", v, sizeof v)) s_maxdist_ws = atoi(v);
        }
        fprintf(stderr, "coop: max distance 4:3=%d widescreen=%d (<=0 = screen)\n", s_maxdist, s_maxdist_ws);
    }
    {
        const char *he = getenv("MQ_COOP_HUD");
        char v[16];
        if (he && *he) s_hud_mirror = strcmp(he, "classic") != 0;
        else if (snes_mod_runtime_feature_option_value_c(COOP_PKG, "coop", "hud", v, sizeof v)) s_hud_mirror = strcmp(v, "classic") != 0;
    }
    {
        const char *se = getenv("MQ_COOP_SPLIT");
        char v[16];
        if (se && *se) s_split = se[0] == '1';
        else if (snes_mod_runtime_feature_option_value_c(COOP_PKG, "coop", "split", v, sizeof v)) s_split = !strcmp(v, "on");
        if (s_split) {
            interp_bridge_add_pre_opcode_hook(0x01E500u, on_screen_clamp);
            interp_bridge_add_pre_opcode_hook(0x0291DDu, on_lock_wait);
            for (int i = 0; i < LOCK_N; i++) interp_bridge_add_pre_opcode_hook(k_lock_go[i][0], on_lock_go);
            interp_bridge_add_pre_opcode_hook(0x01853Du, on_build_done);
            interp_bridge_add_pre_opcode_hook(0x019193u, on_offscreen);
            if (getenv("MQ_SP2_DBG")) { interp_bridge_add_pre_opcode_hook(0x02F458u, dbg_alloc); interp_bridge_add_pre_opcode_hook(0x02F489u, dbg_alloc); interp_bridge_add_pre_opcode_hook(0x0392B1u, dbg_kill); interp_bridge_add_pre_opcode_hook(0x02F2ECu, dbg_alloc); interp_bridge_add_pre_opcode_hook(0x02F311u, dbg_alloc); interp_bridge_add_pre_opcode_hook(0x0392C9u, dbg_kill); }
                    const char *c2 = getenv("MQ_COOP_CAM2");
            if (!(c2 && c2[0] == '0')) {
                interp_bridge_add_pre_opcode_hook(0x0184FEu, on_spawn_done);
                interp_bridge_add_pre_opcode_hook(0x02F1B0u, on_spawn_reset);
                interp_bridge_add_pre_opcode_hook(0x02F389u, on_spawn_entry);
                interp_bridge_add_pre_opcode_hook(0x039213u, on_range);
                interp_bridge_add_pre_opcode_hook(0x01E1BAu, on_pit_test);
                interp_bridge_add_pre_opcode_hook(0x03927Du, on_range_axis);
                interp_bridge_add_pre_opcode_hook(0x03928Fu, on_range_axis);
            }
            const char *db = getenv("MQ_COOP_DBALLOON");
            s_dist_balloon = db && db[0] == '1';
            const char *vl = getenv("MQ_COOP_VLIM");
            if (vl && *vl) s_vlim = atoi(vl);
            fprintf(stderr, "coop: split screen on\n");
        }
    }
    interp_bridge_add_pre_opcode_hook(CAM_OUT_PC, on_cam_out);
    interp_bridge_add_pre_opcode_hook(CAM_OUT2_PC, on_cam_out);
    load_skin();
    const char *pal = getenv("MQ_COOP_P2_PAL");
    if (pal && *pal) s_p2_palette = atoi(pal) & 7;
    fprintf(stderr, "coop: enabled (prototype)%s\n", s_trace ? " trace" : "");
}
