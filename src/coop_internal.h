#ifndef COOP_INTERNAL_H
#define COOP_INTERNAL_H

/* Shared declarations of the co-op mod, which is split over src/coop*.c:
 *   coop.c          core: P2 record/pad swap, per-frame passes, ROM patch, hook install
 *   coop_freepass.c host-added CPU passes whose cycles the beam does not see
 *   coop_death.c    death, balloon respawn, event holds, slot ownership
 *   coop_fx.c       P2's costume effects drawn natively, event pass, distance balloon
 *   coop_split.c    split screen, second spawn camera, camera locks
 *   coop_view2.c    P2's view (the field drawn a second time)
 *   coop_slots.c    object-loop turns, camera in/out, bump
 *   coop_hud.c      per-player HUD
 * State is in WRAM ($7F:EE00 and $7F:F200, see the CO_* macros) so snapshots carry it. */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "common_rtl.h"
#include "snes/interp_bridge.h"
#include "mod_runtime.h"
#include "cpu_state.h"
#include "snes/snes.h"
#include "common_cpu_infra.h"
#include "snes/ppu.h"
#include "snes/dma.h"
#include "beam_frame_driver.h"

/* ---- Free passes ---------------------------------------------------------
 * The extra passes co-op runs on the emulated CPU (P2's sprite build and
 * spawner pass for her split view, P2's own turn) cost SNES cycles that the
 * real game never had: past the field's budget the game lags every other
 * frame (30 fps, and slower with more objects). The split view's passes are
 * a host addition, like a second PPU, so their clocks are taken back: the
 * beam does not see them. MQ_COOP_CYC=1 prints what each pass cost. */
enum { FP_BUILD2, FP_SPAWN2, FP_P2, FP_N };
#define REC        0x0490u
#define REC_LEN    0x50u
/* $7F:EE00-$EEFF: no code reaches it (the BG buffers of $00:84C8 end at
 * $7F:EBFF). Not $7F:F800: that is the upper half of the game's per-type
 * VRAM base table $7F:F700 + type * 2 (types $80-$FF, $02:F621): the
 * stage boss (type $88) wrote $8FC0 over the P2 record ($7F:F810), and
 * P1's coroutine, swapped back from it, ran off into RAM (save2). Old
 * save states are moved over on load (MickeyCoopOnStateLoaded). */
#define CO_BASE    0x1EE00u            /* g_ram index of $7F:EE00 */
#define CO_OLD_BASE 0x1F800u           /* $7F:F800, before: save states only */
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
/* Player globals the player code keeps outside its record (from
 * MQ_COOP_TRACE): hitbox $17F0-$17FF, the player block $1950-$19AF (hurt
 * $1957, mode $1958, animation $1960, ...; $197D-$1982 = last frame's
 * position, saved for P1 by $01:8471 and for P2 by coop_pre: the climber's
 * hook follows it at $00:9ECC), and "being hit" $0344. P2 has his own copy at $7F:F200,
 * swapped in with his record. */
#define CO_G2      0x1F200u
/* P2 picks a costume like P1's in-level selector ($01:F6B5): L / R (pad 2)
 * move a pick through the owned costumes (sound $36), and the costume button
 * ($02D6, held mask $02A6) puts it on, under the same conditions as P1's
 * ($01:F6B0-$F6D5: hearts, not hurt). Runs with P2's status, globals and pad
 * swapped in; the player code then plays the transformation itself.
 * CO_PICK2 = pick + 1, 0 = none. */
#define CO_PICK2   0x1F27Fu            /* $7F:F27F (not $F275: that is CO_HELD, the event hold, which wiped it) */
/* Costume effects. The transformation ($01:DB68) reloads, from $01:DC7E,
 * the body palette (OBJ palette 0, $01:AABB with costume+$0C) and, from
 * $01:DCA4, the effect palette (OBJ palette 1, costume+$2D) and the effect
 * tiles (VRAM words $6200-$65FF, list at $00:C6CD). Both belong to P1 now:
 * P2's pass skips the two loads (she is drawn natively, and her shots are
 * redrawn natively from her costume's tiles, see fx_redraw). */
#define BODYPAL_PC 0x01DC84u           /* JSL $01:AABB (body palette) */
#define FXLOAD_PC  0x01DCA4u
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
#define CO_CAM      (CO_BASE + 0x6A)       /* saved $049C/$049F, +4 = valid */
#define CO_SAFE     (CO_BASE + 0xF2)       /* last firm ground of a living player: x, y words, +4 = valid */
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
/* $01:DCF6: fell into a pit (hidden already). Stock: music stop, jingle,
 * wait, fade, $DF90 lose a life and restart the level. In co-op, while the
 * partner is in play, it is a death like the hearts one: one life, then the
 * balloon (or out). When nobody else is in play the stock path runs; for P2
 * it runs in P1's pass, as on_fade does for a last P2 death. */
#define PIT_PC     0x01DCF6u
/* $03:9C44: a Mickey box was hit and its release object (type $21, handler
 * $03:9C27) starts picking the item ($CDAA table: hearts, coins, ...). With a
 * player down in co-op the box gives him back as a balloon instead. */
#define BOX_ITEM_PC 0x039C44u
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
#define FX_MAX     64
#define FX_SEGS    32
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
/* ---- Split screen (option "split") -------------------------------------
 * The field is SPLIT_EXTRA px wider each side (widescreen.c), the camera
 * keeps the midpoint, and the frame is shown as two halves, one per player,
 * once they are more than half a frame apart. A player who would be pushed
 * out of the field (the partner ran ahead), or who is more than SPLIT_VLIM
 * below the partner, becomes a balloon at once: no life lost, hearts kept,
 * the music keeps playing. Runs between frames: REC = P1, CO_REC = P2. */
#define SPLIT_VLIM 180
#define CO_PREV    (CO_BASE + 0xA0)    /* last frame's x, y of P1 then P2 (in the unused swap scratch) */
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
/* The frame's two halves: latched before each frame, applied in draw_frame. */
#define SPLIT_HUD_H 48                            /* the HUD's lines: drawn without BG3, HUD put back on top */
/* "!" over the head of a player about to be ballooned by distance: the
 * partner is within SPLIT_WARN of the edge (split_far), or they are within
 * SPLIT_WARN of the vertical limit (both). Field coords of the feet. */
#define SPLIT_WARN 40
/* { exit when the camera has arrived, the wait's BRK } */
#define LOCK_N 6
/* $01:853D, after the sprite build ($01:910E + $01:91CE, JSLs at $01:8535):
 * build it again from P2's camera into the same buffer, keep that, and put
 * P1's buffer and cameras back. The buffer is uploaded at the next NMI, so
 * the view drawn at the end of a frame uses the copy of the frame before. */
#define SPR_LEN  0x220                      /* $7E:FA80-$7E:FC9F */
#define GRAB_TYPE  0x5C
/* Springy branch (type $2B, $03:A62A): its turn sees one player, the
 * nearest, and only that one is tested for standing on it ($03:A66E: sets
 * $198D, the bounce). With both on it, or one stepping on while the other
 * rides, the other lost it and fell. After its turn the stand test runs
 * once more for the other player, in his context: JSR $A66E made by hand,
 * returning to $03:9139 (this hook again, which puts the context back). */
#define RIDE_TYPE  0x2B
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
#define HUD(row, col) (0xD800u + (row) * 0x40u + (col) * 2u)
#define BLANK      0x0020u
#define ICON_GREY  0x3000u                   /* palette 4 */
typedef struct { int16_t x, y; uint8_t tile, flags; } MapPiece;   /* flags: OAM attr flips | 1 = 16x16 */
#define MAP_PIECES 8
#define MAP_RING   (CO_G2 + 0xC0)
#define MAP_IDX    (CO_G2 + 0xB0)
#define MAP_ON     (CO_G2 + 0xB1)
#define TRAIL      12
#define AIR_STEP 30
#define COOP_PKG "mq.coop"

/* ---- shared state ---- */
extern int s_coop_on;
extern int g_mickey_mirror_input;
extern int s_spawn2;
extern int s_in_level;
extern uint16_t s_fx_pal[4][16];
extern uint16_t s_fx_pal_dst[4], s_fx_pal_n[4];
extern uint8_t s_fx_tiles[4][4][8];
extern int s_fx_ntiles[4];
extern int s_fx_ok;
extern int s_snd_trace;
extern int s_split;
extern int s_maxdist, s_maxdist_ws;
extern int s_revive_cost;               /* coins paid by an out player (0 lives) pressing Start to come back as a balloon; <0 = off */
extern int s_build2;
extern uint8_t s_eswap_q;
extern int s_vlim;
extern int s_split_view, s_split_a, s_split_b;
extern int s_dist_balloon;
extern uint32_t *s_v1buf;
extern int s_v1ok, s_v1cx, s_v1cy;
extern int s_v2ok, s_v2w, s_v2dx, s_v2dy, s_v2sx;
extern uint32_t *s_v2buf;
extern const uint32_t k_lock_go[LOCK_N][2];
extern size_t s_v2_romsz;
extern int s_push;
extern int s_hud_mirror;

/* ---- shared functions ---- */
int MickeyWsExtra(void);
void MickeyCoopFxObjects(const PpuExtraObject *o, size_t n);
/* coop_vblk.c: virtual sprite VRAM blocks (split screen) */
void MickeyCoopVblkObjects(const PpuExtraObject *o, size_t n);
int MickeyCoopVblkIsView1(const PpuExtraObject *o);
/* coop_fx.c: P2's costume effects per view; coop_view2.c: buffer the next view-2 build fills */
int MickeyCoopFxIsView1(const PpuExtraObject *o);
size_t MickeyCoopFxView2(int k, const PpuExtraObject **o);
int MickeyCoopV2NextBuf(void);
size_t MickeyCoopVblkView2(const PpuExtraObject **o);
void vblk_install(const uint8_t *rom, size_t size);
void vblk_state_loaded(void);
void vblk_build_start(int view);
void vblk_obj_drawn(int view, uint16_t d, uint16_t x0, uint16_t x1);
void vblk_build_end(int view);
int MickeyCoopSkinP2Cam(const PpuExtraObject *o, int *cx, int *cy);
int MickeyWsBoss(void);
int MickeyWsSpawnRerun(void);
void MickeyWsBlankView(uint32_t *buf, int fw, int fh, int cam, int camy);
void MickeyWsCamSnap(void);
int MickeyCoopSkinIsHud(const PpuExtraObject *o);
int MickeyWsLayerBlocks(uint32_t layer);
int MickeyCoopSkinLoad(const char *dir);
int MickeyCoopSkinActive(void);
int MickeyCoopSkinFaceSheet(void);
void MickeyCoopSkinLatch(int valid, int sx, int sy, int left, int state, int frame, int costume, int slot, int blink);
void MickeyCoopSkinCam(int cx, int cy);
void MickeyCoopSkinHud(int on, int face, int face_x, int grey);
void MickeyCoopSkinPrio(int prio);
int MickeyCoinsUncapped(void);
int32_t MickeyCoinsGet(void);
void MickeyCoinsSet(int32_t v);
void MickeyCoopBalloon(int idx, int on, int sx, int sy, int blink);
void MickeyCoopMapLatch(int on, int x, int y, int pose, int flip, int costume);
void MickeyCoopMapPieces(int n, const MapPiece *p);
void MickeyCoopAir(int idx, int on, int x, int y, int n, int dir, int blink);
int MickeyCoopHudP1Col(void);
void fp_begin(int k);
void fp_end(int k, int refund);
void swap_record(void);
void swap_bytes(uint32_t a, uint32_t b, uint32_t n);
void swap_globals(void);
void swap_pstate(void);
void swap_lives(void);
void fx_capture(const uint8_t *rom, size_t size);
uint16_t rd16(uint32_t a);
void wr16(uint32_t a, uint16_t v);
void select_pad2(void);
uint8_t *pl(int p);
int cur_player(void);
uint32_t rec_of(int p);
int in_play(int p);
int alive(int p);
void redirect(uint32_t pc);
void on_sound(CpuState *cpu, uint32_t pc24);
void music_watch(void);
void queue_sound(uint8_t id);
void death_reset(void);
void on_death(CpuState *cpu, uint32_t pc24);
void on_pit(CpuState *cpu, uint32_t pc24);
void on_box_item(CpuState *cpu, uint32_t pc24);
void on_body_pal(CpuState *c, uint32_t pc);
void on_fx_load(CpuState *c, uint32_t pc);
void on_freeze(CpuState *c, uint32_t pc);
void park(int p);
void on_fade(CpuState *cpu, uint32_t pc24);
void on_swap(CpuState *c, uint32_t pc);
void on_lives_dec(CpuState *c, uint32_t pc);
void on_clear_swap(CpuState *c, uint32_t pc);
void on_continue(CpuState *c, uint32_t pc);
void on_new_game(CpuState *c, uint32_t pc);
void on_hold(CpuState *c, uint32_t pc);
void on_wall(CpuState *c, uint32_t pc);
void on_door_call(CpuState *c, uint32_t pc);
void on_door_done(CpuState *c, uint32_t pc);
void fix_turn(void);
void on_gameover(CpuState *c, uint32_t pc);
void on_parked(CpuState *cpu, uint32_t pc24);
void death_frame(void);
void swap_p2_context(void);
int owner_p2(int n);
int owner_p1(int n);
void set_owner(int n, int v);
int dist(uint32_t rec, const uint8_t *e);
void on_build_start(CpuState *c, uint32_t pc);
void on_obj_draw(CpuState *c, uint32_t pc);
void on_obj_drawn(CpuState *c, uint32_t pc);
void swap_hook(void);
void on_hook_drawn(CpuState *c, uint32_t pc);
void on_build_end(CpuState *cpu, uint32_t pc);
int gfxq_drop_player(unsigned c0);
int ev_player(void);
void ev_pass(void);
void ev_frame(void);
int balloon_safe(int p);
void distance_balloon(int p);
void lr_balloon(void);
int split_far(int lo, int hi);
int in_view(int p);
int cam2_on(void);
void cam2_pos(int *cx, int *cy);
void on_spawn_done(CpuState *c, uint32_t pc);
void on_range_axis(CpuState *c, uint32_t pc);
void on_pit_test(CpuState *c, uint32_t pc);
void dbg_kill(CpuState *c, uint32_t pc);
void dbg_alloc(CpuState *c, uint32_t pc);
void on_spawn_entry(CpuState *c, uint32_t pc);
void on_spawn_fail(CpuState *c, uint32_t pc);
void on_spawn_reset(CpuState *c, uint32_t pc);
void on_range(CpuState *c, uint32_t pc);
int mid_pass(void);
void split_frame(void);
void split_warn_frame(void);
void on_lock_wait(CpuState *c, uint32_t pc);
void on_lock_go(CpuState *c, uint32_t pc);
int lock_pending(void);
int lock_hold_cam(int old, int cam);
int lock_reach_cam(int old, int cx);
void lock_cam_y(void);
int lock_pull_cam(int cam);
void on_fight_init(CpuState *c, uint32_t pc);
void on_b5_go(CpuState *c, uint32_t pc);
void on_scroll_lock(CpuState *c, uint32_t pc);
void on_screen_clamp(CpuState *cpu, uint32_t pc);
void on_build_done(CpuState *c, uint32_t pc);
void on_offscreen(CpuState *c, uint32_t pc);
void on_blk_queue(CpuState *c, uint32_t pc);
void on_slot_start(CpuState *cpu, uint32_t pc24);
void on_slot_end(CpuState *cpu, uint32_t pc24);
void on_ride_cut(CpuState *cpu, uint32_t pc24);
void on_cam_in(CpuState *c, uint32_t pc);
void on_bump(CpuState *c, uint32_t pc);
void on_cam_out(CpuState *c, uint32_t pc);

#endif
