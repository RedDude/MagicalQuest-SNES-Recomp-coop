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
 * State lives in WRAM so snapshots and netplay carry it: $7F:EE00.
 * Switch: the "mq.coop" mod package (mods/preloaded/packages/mq.coop), on by
 * default; MQ_COOP=0/1 overrides it for dev runs. MQ_COOP_TRACE=1 logs low-WRAM bytes the P2 pass
 * writes outside the record (globals that still need per-player handling). */
#include "coop_internal.h"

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
 * State lives in WRAM so snapshots and netplay carry it: $7F:EE00.
 * Switch: the "mq.coop" mod package (mods/preloaded/packages/mq.coop), on by
 * default; MQ_COOP=0/1 overrides it for dev runs. MQ_COOP_TRACE=1 logs low-WRAM bytes the P2 pass
 * writes outside the record (globals that still need per-player handling). */

static int s_trace;
int s_coop_on;
/* Cheat menu (src/cheats.c): P2 reads P1's pad instead of her own. */
int g_mickey_mirror_input;
int g_mickey_swap_input;               /* cheats.c: P1 plays with pad 2, P2 with pad 1 */
int s_spawn2;                   /* 1 while P2's spawn pass runs (split) */
int s_in_level;                 /* the level HUD is up (set each frame) */
static uint8_t s_shadow[0x2000];

void swap_record(void)
{
    uint8_t t[REC_LEN];
    memcpy(t, g_ram + REC, REC_LEN);
    memcpy(g_ram + REC, g_ram + CO_REC, REC_LEN);
    memcpy(g_ram + CO_REC, t, REC_LEN);
    /* Stage $13's ground kind goes by the player's place: a task sets it each
     * frame from slot 0 ($01:B084: x >= $104 ? 4 (ice) : 2), so with P1
     * outside the arena P2 fell through its ice. Set it for whoever is in
     * slot 0 now. */
    if (g_ram[0x02AD] == 0x13 && (g_ram[0x1998] == 2 || g_ram[0x1998] == 4))
        g_ram[0x1998] = rd16(REC + 0x0C) >= 0x104 ? 4 : 2;
}

void swap_bytes(uint32_t a, uint32_t b, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++) { uint8_t t = g_ram[a + i]; g_ram[a + i] = g_ram[b + i]; g_ram[b + i] = t; }
}
void swap_globals(void)
{
    swap_bytes(0x17F0, CO_G2 + 0x00, 0x10);
    /* $1957-$19AF. Not $1950-$1956: the VRAM block allocator's use counts
     * and owners ($194F+X / $1953+X, $02:F5EF-$F66A, freed at $03:92F6) are
     * the game's, not a player's. Swapped, an object spawned in P2's context
     * (the 1-1 wizard, when Minnie starts the cutscene) got a block in use. */
    /* $1998 is the level's ground kind (4 = ice: floor test $02:ADAD and the
     * slide tables; set once at the level's load, $01:B090), not a player's:
     * kept shared, or P2 walked an ice slope with her stale copy and fell
     * through it (save3). */
    uint8_t ground = g_ram[0x1998];
    swap_bytes(0x1957, CO_G2 + 0x17, 0x59);
    g_ram[0x1998] = ground;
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

void swap_pstate(void)
{
    uint8_t t[PSTATE_LEN];
    memcpy(t, g_ram + PSTATE, PSTATE_LEN);
    memcpy(g_ram + PSTATE, g_ram + CO_PSTATE, PSTATE_LEN);
    memcpy(g_ram + CO_PSTATE, t, PSTATE_LEN);
}

void swap_lives(void)
{
    uint8_t t = g_ram[0x0372]; g_ram[0x0372] = g_ram[CO_LIVES2]; g_ram[CO_LIVES2] = t;
}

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

uint16_t rd16(uint32_t a) { return (uint16_t)(g_ram[a] | g_ram[a + 1] << 8); }
void wr16(uint32_t a, uint16_t v) { g_ram[a] = (uint8_t)v; g_ram[a + 1] = (uint8_t)(v >> 8); }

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

/* Same as $01:BC01 with pad index 1. */
void select_pad2(void)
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

static uint8_t s_intro_seen, s_entry_drop;

static void coop_pre(CpuState *cpu, uint32_t pc24)
{
    (void)cpu; (void)pc24;
    uint8_t p1_state = g_ram[REC];
    if (g_ram[CO_ESWAP]) { g_ram[CO_ESWAP] = 0; memcpy(g_ram + 0x02D0, g_ram + CO_EPAD, 10); swap_p2_context(); }
    /* $005C = main task: $BC/$A0/$F8 are the intro cutscenes and the map.
     * Their "player" is a cutscene actor (x=$FFE0 walking in): a clone of
     * it carried into the level stuck in its scripted state, off-screen. */
    uint8_t task = g_ram[0x005C];
    if (p1_state == 0 || task == 0xBC || task == 0xA0 || task == 0xF8) {
        /* no player (level loading) or a cutscene: drop P2 */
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
    /* $02A0 bit 7 = "taken by an event" (house, door, level exit set it with
     * INC $0383); $01:E09A copies any non-zero $02A0 into +8 bit 7, which the
     * touch test ($03:FADE) skips: untouchable. An event that ended in P1's
     * context leaves P2's copy set forever (save1: Minnie invincible). With
     * no event running it is stale. */
    if (g_ram[CO_ACTIVE] && (g_ram[0x02A0] & 0x80) && !g_ram[CO_EV] && !g_ram[0x0383] && !g_ram[CO_DOOR2]) {
        g_ram[0x02A0] &= 0x7F;
        g_ram[REC + 0x08] &= 0x7F;
        fprintf(stderr, "coop: P2's stale event flag ($02A0 bit 7) cleared\n");
    }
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

int MickeyCoopEnabled(void) { return s_coop_on; }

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

static void dbg_lock(CpuState *c, uint32_t pc)
{
    fprintf(stderr, "lock: f=%u pc=%06X 2A0=%02X 8D=%u 8F=%u inp2=%u D=%04X p1 %04X,%04X p2 %04X,%04X cam %04X,%04X\n", (unsigned)snes_frame_counter, pc, g_ram[0x02A0],
            g_ram[0x1D8D], g_ram[0x1D8F], g_ram[CO_INP2], c->D, rd16(0x049C), rd16(0x049F), rd16(CO_REC + 0x0C), rd16(CO_REC + 0x0F), rd16(0x1AF1), rd16(0x1AF5));
}

/* $02:F1B0, a level's spawn set-up. The block used to sit at $7F:F800, in
 * the game's type table that this set-up clears: P2 was wiped and cloned
 * again on the level's first frame, in Mickey's entry (the drop). At
 * $7F:EE00 nothing clears it: do it here, keeping what is P2's own
 * across levels (status, lives, costume, coins high byte). */
static void on_level_setup(CpuState *c, uint32_t pc)
{
    (void)c; (void)pc;
    if (!g_ram[CO_ACTIVE]) return;
    if (MickeyWsSpawnRerun()) return;      /* the width changed or a state was loaded: same level, P2 stays */
    uint8_t keep[0x20];
    memcpy(keep, g_ram + CO_PSTATE, sizeof keep);       /* $E0-$FF */
    memset(g_ram + CO_BASE, 0, 0xE0);
    memcpy(g_ram + CO_PSTATE, keep, sizeof keep);
    g_ram[CO_HOLD2] = 0; g_ram[CO_FINAL2] = 0; g_ram[CO_SOFT] = 0;
    memset(g_ram + CO_SAFE, 0, 5);
    death_reset();
    fprintf(stderr, "coop: level set-up, P2 cloned again on its first frame\n");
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
    interp_bridge_add_pre_opcode_hook(0x029E6Fu, on_ride_cut);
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
    interp_bridge_add_pre_opcode_hook(0x01E1B0u, on_pit_test);
    interp_bridge_add_pre_opcode_hook(0x02F1B0u, on_level_setup);
    if (getenv("MQ_DBG_LOCK")) {
        static const uint32_t k[] = { 0x028818, 0x01E09A, 0x01EB54, 0x01ED0C, 0x01F409, 0x01C7B7, 0x018A35, 0x01D4CF, 0x018A8E, 0x01D4CC, 0x01DF41, 0x01F1A5, 0x0291EA, 0x029206, 0x02B0D4, 0x02B12C,
                                      0x02B2C2, 0x02BACA, 0x02BB4C, 0x039527, 0x03CC37, 0x03E78E, 0x03FD61 };
        for (size_t i = 0; i < sizeof k / sizeof k[0]; i++) interp_bridge_add_pre_opcode_hook(k[i], dbg_lock);
    }
    interp_bridge_add_pre_opcode_hook(BOX_ITEM_PC, on_box_item);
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
        const char *re = getenv("MQ_COOP_REVIVE");
        char v[16];
        if (re && *re) s_revive_cost = atoi(re);
        else if (snes_mod_runtime_feature_option_value_c(COOP_PKG, "coop", "revive_cost", v, sizeof v)) s_revive_cost = atoi(v);
        fprintf(stderr, "coop: revive cost %d coins (<0 = off)\n", s_revive_cost);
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
            interp_bridge_add_pre_opcode_hook(0x01853Du, on_build_done);
            interp_bridge_add_pre_opcode_hook(0x019193u, on_offscreen);
            if (getenv("MQ_SP2_DBG")) { interp_bridge_add_pre_opcode_hook(0x02F458u, dbg_alloc); interp_bridge_add_pre_opcode_hook(0x0392B1u, dbg_kill); interp_bridge_add_pre_opcode_hook(0x02F2ECu, dbg_alloc); interp_bridge_add_pre_opcode_hook(0x02F311u, dbg_alloc); interp_bridge_add_pre_opcode_hook(0x0392C9u, dbg_kill); }
                    const char *c2 = getenv("MQ_COOP_CAM2");
            if (!(c2 && c2[0] == '0')) {
                interp_bridge_add_pre_opcode_hook(0x0184FEu, on_spawn_done);
                interp_bridge_add_pre_opcode_hook(0x02F1B0u, on_spawn_reset);
                interp_bridge_add_pre_opcode_hook(0x02F389u, on_spawn_entry);
                interp_bridge_add_pre_opcode_hook(0x02F489u, on_spawn_fail);
                interp_bridge_add_pre_opcode_hook(0x039213u, on_range);
                interp_bridge_add_pre_opcode_hook(0x03927Du, on_range_axis);
                interp_bridge_add_pre_opcode_hook(0x03928Fu, on_range_axis);
            }
            const char *db = getenv("MQ_COOP_DBALLOON");
            s_dist_balloon = db && db[0] == '1';
            const char *vl = getenv("MQ_COOP_VLIM");
            if (vl && *vl) s_vlim = atoi(vl);
            vblk_install(rom, size);
            fprintf(stderr, "coop: split screen on\n");
        }
    }
    /* boss / mid-boss starts: both players, split or not */
    for (int i = 0; i < LOCK_N; i++) interp_bridge_add_pre_opcode_hook(k_lock_go[i][0], on_lock_go);
    interp_bridge_add_pre_opcode_hook(0x03DBBDu, on_fight_init);
    interp_bridge_add_pre_opcode_hook(0x02B082u, on_fight_init);
    interp_bridge_add_pre_opcode_hook(0x08FCB2u, on_b5_go);
    interp_bridge_add_pre_opcode_hook(0x02BAC8u, on_scroll_lock);
    interp_bridge_add_pre_opcode_hook(CAM_OUT_PC, on_cam_out);
    interp_bridge_add_pre_opcode_hook(CAM_OUT2_PC, on_cam_out);
    load_skin();
    const char *pal = getenv("MQ_COOP_P2_PAL");
    if (pal && *pal) s_p2_palette = atoi(pal) & 7;
    fprintf(stderr, "coop: enabled (prototype)%s\n", s_trace ? " trace" : "");
}
