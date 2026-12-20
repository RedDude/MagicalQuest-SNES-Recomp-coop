/*
 * Magical Quest Starring Mickey Mouse, The - desktop host shim.
 *
 * Identity and hooks, nothing else. The host itself is the framework's
 * (snesrecomp/runner/src/desktop/host_main.h): the pre-boot launcher, ROM
 * resolution and digest checks, config.ini and keybinds.ini, the window and
 * the SDL / OpenGL presenters, audio, gamepads, the in-game save-state
 * browser and rewind filmstrip, the OSD, the pacing clock, crash handlers and
 * the post-mortem report, mod packages, Generate & rebuild, and the netplay
 * barrier when the project is built with it. A fix there reaches this
 * project on a submodule pull; nothing in this file needs to change for it.
 *
 * This file used to BE the host -- a ~700-line copy made at scaffold time --
 * so every project scaffolded before a fix kept the bug. Two ports of the
 * same game, a week apart, had different hosts.
 *
 * Nothing here ever ships a ROM. The player supplies one; the host makes
 * that easy (launcher, then positional argument, then a copy beside the
 * executable, then the rom.cfg cache, then a file picker) and checks what it
 * is handed against the digests in rom_identity.txt.
 *
 * Grow this file only with what is specific to THIS title: a custom
 * presenter (prepare_frame / draw_frame), an SPC player, a pacing rule
 * (keep_pacing_debt), a Mods provider. See SnesDesktopHostGame for the
 * complete list of hooks and what each is for.
 */

#include "host_main.h"
#include "desktop/display_aspect.h"
#include "game_rtl.h"
#include "common_rtl.h"
#include "snes/ppu.h"
#include "snesrecomp_rom_identity.h"  /* generated from rom_identity.txt */

#ifndef __ANDROID__
#define SDL_MAIN_HANDLED 1
#endif
#include "desktop/sdl_compat.h"
#ifdef __ANDROID__
/* SDLActivity loads libmain.so and dlsyms its SDL_main. */
#define main SDL_main
#endif

#ifndef SNES_GAME_VERSION
#define SNES_GAME_VERSION "dev"
#endif


int MickeyWsFrameWidth(int drawable_w, int drawable_h);           /* src/widescreen.c */
void MickeyWsBeforeFrame(void);
void MickeyWsOnRomLoaded(const uint8_t *rom, size_t size);
int MickeyWsBlankMargins(uint8_t *dst, size_t pitch, int fw, int fh);
static void MickeyPrepareFrame(
    int drawable_w, int drawable_h,
    int *frame_w, int *frame_h)
{
    *frame_w = MickeyWsFrameWidth(drawable_w, drawable_h);   /* 256 unless mq.widescreen */
    *frame_h = 224;
}
/* Dev aid: MQ_FREEZE_TIMER=1 pins the in-game clock (see MickeyBeforeRunFrame). */
#include <stdlib.h>

/* $01:88B8 counts the level clock ($035D-$035F, three decimal digits) down
 * one second each time the sub-counter $0360 (reloaded with $40) reaches
 * zero. Holding $0360 at $40 before each frame stops the clock wherever it
 * stands, in every level. */
int  MickeyCoopEnabled(void);   /* src/coop.c */
void MickeyCheatsBeforeFrame(void);                                  /* src/cheats.c */
int  MickeyCheatsOpen(void);
int  MickeyFrameCounterOn(void);
void MickeyCheatsDraw(uint8_t *dst, size_t pitch, int fw, int fh);
int  MickeyCollisionViewOn(void);
void MickeyCollisionViewDraw(uint8_t *dst, size_t pitch, int fw, int fh);
void MickeyCheatsOnRomLoaded(const uint8_t *rom, size_t size);
void MickeyCoopHudFrame(void);
void MickeyCoopSkinRefresh(void);
static void MickeyBeforeRunFrame(void)
{
    static int freeze = -1;
    if (freeze < 0) {
        const char *v = getenv("MQ_FREEZE_TIMER");
        freeze = v ? v[0] == '1' : 0;
    }
    /* Co-op has no level clock: hold it, and the HUD hides it. */
    if (freeze || MickeyCoopEnabled()) g_ram[0x0360] = 0x40;
    {   /* Dev aid: MQ_LOADSTATE=<slot> loads that save state on frame 60. */
        static int n;
        const char *ls = getenv("MQ_LOADSTATE");
        if (ls && *ls && ++n == 60) RtlSaveLoad(kSaveLoad_Load, atoi(ls));
    }
    MickeyCoopHudFrame();
    MickeyCheatsBeforeFrame();
    MickeyCoopSkinRefresh();
    MickeyWsBeforeFrame();
}

/* Dev aid: MQ_START_LEVEL="<world>:<area>[:1p|2p][:<costume>]" boots straight
 * into a level, skipping the Capcom/Disney logos, title and story intro.
 *
 * Reset starts task id $00, whose entry ($0E:FE00 -> $01:8000) does hardware
 * and graphics init, then the logos/title. The attract-mode demo (inside that
 * same task, $01:80B9) sets world $02AB, area $02AC, costume $02B3 and owned
 * costumes $02C0-$02C3, then JMPs to $01:814B (new-game init, then level
 * start at $01:8345). We patch the in-memory ROM -- after the digest check,
 * before SnesInit copies it -- so the task jumps from the end of init
 * ($01:804B) to a stub in the $FF padding at $06:E120 that does the same
 * setup as a real (non-demo) game. world/area are 0-based. */
#include <string.h>
#include <stdio.h>
void MickeyCoopOnRomLoaded(uint8_t *rom, size_t size);   /* src/coop.c */
void MickeyCoinsOnRomLoaded(uint8_t *rom, size_t size);  /* src/coins.c */
void MickeyRunOnRomLoaded(const uint8_t *rom, size_t size);   /* src/run.c */
extern uint8_t g_fastrom_emu;                            /* snesrecomp cpu_state.h */
static void MickeyOnRomLoaded(const uint8_t *rom_const, size_t size)
{
    /* FastROM timing is required: with ROM at 8 clocks the extra co-op work
     * (P2 turns, swaps, hooks) pushes frames into lag from a fresh game and
     * breaks the HUD and co-op. config.ini FastROM=0 is ignored. */
    if (!g_fastrom_emu) {
        fprintf(stderr, "FastROM=0 ignored: required by this build\n");
        g_fastrom_emu = 1;
    }
    MickeyCoopOnRomLoaded((uint8_t *)rom_const, size);
    MickeyCoinsOnRomLoaded((uint8_t *)rom_const, size);
    MickeyCheatsOnRomLoaded(rom_const, size);
    MickeyRunOnRomLoaded(rom_const, size);
    MickeyWsOnRomLoaded(rom_const, size);
    const char *spec = getenv("MQ_START_LEVEL");
    if (!spec || !*spec || size < 0x40000) return;
    int world = 0, area = 0, costume = 0, two_p = 1;
    char mode[4] = "2p";
    int n = sscanf(spec, "%d:%d:%3[^:]:%d", &world, &area, mode, &costume);
    if (n < 2) { fprintf(stderr, "MQ_START_LEVEL: expected world:area\n"); return; }
    if (n >= 3) two_p = strcmp(mode, "1p") != 0;
    uint8_t *rom = (uint8_t *)rom_const;   /* host's private copy, pre-SnesInit */
    const size_t stub_at = 0x06 * 0x8000 + (0xE120 - 0x8000);
    const size_t hook_at = 0x01 * 0x8000 + (0x804B - 0x8000);
    for (int i = 0; i < 64; i++)
        if (rom[stub_at + i] != 0xFF) { fprintf(stderr, "MQ_START_LEVEL: stub space in use\n"); return; }
    const uint8_t stub[] = {
        0xE2, 0x30,                         /* SEP #$30                       */
        0xA9, (uint8_t)two_p, 0x8D, 0x88, 0x02, /* LDA #2p   : STA $0288 2P mode  */
        0x9C, 0x89, 0x02,                   /* STZ $0289  P1 starts           */
        0x9C, 0x8A, 0x02,                   /* STZ $028A  not a demo          */
        0xA9, (uint8_t)world, 0x8D, 0xAB, 0x02, /* STA $02AB  world               */
        0xA9, (uint8_t)area, 0x8D, 0xAC, 0x02,  /* STA $02AC  area                */
        0xA9, (uint8_t)costume, 0x8D, 0xB3, 0x02, /* STA $02B3 costume            */
        0xA9, 0x01, 0x8D, 0xC0, 0x02,       /* $02C0 = 1  normal outfit owned */
        0x9C, 0x73, 0x03,                   /* STZ $0373                      */
        0x5C, 0x4B, 0x81, 0x01,             /* JML $01:814B  init + level     */
    };
    memcpy(rom + stub_at, stub, sizeof stub);
    if (costume >= 1 && costume <= 3) {     /* own the chosen costume too */
        /* insert "LDA #1 : STA $02C0+c" by reusing the $02C0 store slot */
        rom[stub_at + 31] = (uint8_t)(0xC0 + costume);
    }
    const uint8_t hook[] = { 0x5C, 0x20, 0xE1, 0x06 }; /* JML $06:E120 */
    memcpy(rom + hook_at, hook, sizeof hook);
    fprintf(stderr, "MQ_START_LEVEL: world %d area %d %s costume %d\n",
            world, area, two_p ? "2P" : "1P", costume);
}

int MickeyCoopSkinActive(void);                                   /* src/coop_skin.c */
int MickeyDevShotEnabled(void);
void MickeyDevShot(const uint8_t *dst, size_t pitch, int fw, int fh);
int MickeyCoopDrawFrame(uint8_t *dst, size_t pitch, const uint8_t *field, int fw, int fh, double alpha);
int MickeyCoopSplitActive(void);
int MickeyWsTakeJump(void);                                      /* src/widescreen.c */                                  /* src/coop.c */
void MickeyCoopSplitDraw(uint8_t *dst, size_t pitch, int fw, int fh);
void MickeyCoopView2Render(void);                                 /* src/coop.c */
void MickeyCoopCycReport(void);
static void MickeyEndSimFrame(const uint8_t *field, unsigned number) { (void)field; (void)number; MickeyCoopView2Render(); MickeyCoopCycReport(); }
static int MickeyDrawFrame(uint8_t *dst, size_t pitch, const uint8_t *field, int fw, int fh, double alpha)
{
    int open = MickeyCheatsOpen() || MickeyFrameCounterOn();
    int shot = MickeyDevShotEnabled();
    int blank = MickeyWsBlankMargins(NULL, 0, fw, 0);         /* outside a level, wide frame */
    int split = MickeyCoopSplitActive();
    int colv = MickeyCollisionViewOn();
    /* The frame the camera jumped (widescreen.c on_stream): the last picture again. */
    static uint8_t *last; static size_t last_sz; static int last_ok;
    size_t need = (size_t)fw * fh * 4;
    if (MickeyWsTakeJump() && last_ok && last_sz == need) {
        for (int y = 0; y < fh; y++) memcpy(dst + (size_t)y * pitch, last + (size_t)y * fw * 4, (size_t)fw * 4);
        return 1;
    }
    if (last_sz != need) { free(last); last = (uint8_t *)malloc(need); last_sz = last ? need : 0; last_ok = 0; }
    if (!MickeyCoopSkinActive() && !open && !shot && !blank && !split && !colv) {
        if (last) { memcpy(last, field, need); last_ok = 1; }
        return 0;                                  /* host copies the PPU frame */
    }
    if (MickeyCoopSkinActive()) MickeyCoopDrawFrame(dst, pitch, field, fw, fh, alpha);
    else for (int y = 0; y < fh; y++) memcpy(dst + (size_t)y * pitch, field + (size_t)y * fw * 4, (size_t)fw * 4);
    MickeyCollisionViewDraw(dst, pitch, fw, fh);
    MickeyWsBlankMargins(dst, pitch, fw, fh);
    MickeyCoopSplitDraw(dst, pitch, fw, fh);
    MickeyCheatsDraw(dst, pitch, fw, fh);
    MickeyDevShot(dst, pitch, fw, fh);
    if (last) { for (int y = 0; y < fh; y++) memcpy(last + (size_t)y * fw * 4, dst + (size_t)y * pitch, (size_t)fw * 4); last_ok = 1; }
    return 1;
}

static const SnesDesktopHostGame kGameHost = {
    .draw_frame           = MickeyDrawFrame,
    .before_run_frame     = MickeyBeforeRunFrame,
    .end_sim_frame        = MickeyEndSimFrame,
    .on_rom_loaded        = MickeyOnRomLoaded,
    .display_name        = "Magical Quest Starring Mickey Mouse, The",
    .window_title        = "Magical Quest Starring Mickey Mouse, The",
    .region              = SNESRECOMP_ROM_REGION,
    .rom_file            = SNESRECOMP_ROM_FILE,
    .expected_sha256_hex = SNESRECOMP_ROM_EXPECTED_SHA256,
    .expected_crc32_hex  = SNESRECOMP_ROM_EXPECTED_CRC32,
    .game_id             = SNESRECOMP_ROM_GAME_ID,
    .build_version       = SNES_GAME_VERSION,
    .game_info           = &kGameInfo,
    .widescreen_supported = 0,
    .native_widescreen    = 1,
    .prepare_frame        = MickeyPrepareFrame,
    .num_players         = 2,
    /* Battery-backed SRAM shows the launcher's SAVES panel. Leave NULL for a
     * title without one. The path is exe-relative. */
    .sram_path           = "saves/save.srm",
};

#ifndef __ANDROID__
#undef main   /* desktop: keep plain main() even if SDL_main.h remapped it */
#endif
int main(int argc, char **argv)
{
    return snesrecomp_desktop_main(&kGameHost, argc, argv);
}
