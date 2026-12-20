/* Co-op P2 skin: draws player 2 natively from a PNG sheet over the PPU frame
 * (draw_frame), instead of through the game's sprites. The game has one
 * dynamically uploaded set of player tiles and no reliably free sprite VRAM
 * (enemy and costume graphics move per level), so P2 can't get his own tiles.
 * Drawing natively also lifts the SNES limits: any size, full colour.
 *
 * Skin folder: skin.ini + the sheet. Format (one key per line, ';' comments):
 *   sheet  = minnie.png       PNG with a transparent background
 *   cell   = 96 80            grid cell size; frame n = row n/cols, col n%cols
 *   faces  = right            which way the sheet's frames face
 *   offset = 0 0              pixel nudge of the feet anchor
 *   state.XX = f f f [@N]     frames for P2 action state XX (hex, record +$2D),
 *                             each shown N game frames (default 8)
 *   default = f               frame for states without a line
 *   map = frame               (preferred) pick the sheet frame from Mickey's
 *                             own animation frame (record +$27, 0..90, index
 *                             into the metasprite table $7E:2000 and the tile
 *                             table $00:8822). Sheet frame n = Mickey frame n,
 *                             so the skin animates exactly like Mickey.
 *   frame.NN = f              (map = frame) override for Mickey frame NN (dec)
 *   sheet.C = file.png        sheet for costume C ($02B3: 1 magician,
 *                             2 firefighter, 3 climber), same cell size, in
 *                             the order of that costume's frame table
 *                             (48 / 45 / 96 frames). Missing = use `sheet`.
 * Each frame is anchored at the bottom centre of its opaque pixels, placed on
 * P2's feet. Unknown states are logged once so they can be added. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include "common_rtl.h"
#include "snes/ppu.h"

extern unsigned char *stbi_load(const char *filename, int *x, int *y, int *comp, int req_comp);
extern void stbi_image_free(void *retval_from_stbi_load);

static char s_skin_dir[512];
#define MAX_FRAMES 64
typedef struct { uint8_t frames[MAX_FRAMES]; int count, hold; } SkinAnim;

/* One sheet per costume ($02B3: 0 normal, 1 magician, 2 firefighter, 3 climber). */
#define MAX_COSTUMES 4
typedef struct {
    uint8_t *px; int w, h, cols, nframes;
    int bx0[512], bx1[512], by1[512];   /* per-frame opaque bbox (x0,x1 excl, bottom excl) */
} Sheet;

static struct {
    int loaded;
    Sheet sh[MAX_COSTUMES];             /* RGBA; sh[0] is the fallback */
    int cell_w, cell_h;
    int faces_left;
    int off_x, off_y;
    int def_frame;
    int by_frame;
    int16_t fmap[256];                  /* Mickey frame -> sheet frame, -1 = same */
    SkinAnim anim[256];
    uint8_t has[256];
} S;

/* Latched each simulated frame by coop.c */
static struct { int valid, x, y, left, state, frame, costume, hud, face, face_x, grey; unsigned tick, frames; int slot, blink; } P;
static int s_prio = -1;                 /* sprite priority of P1's body (coop.c), -1 = unknown */
void MickeyCoopSkinPrio(int prio) { s_prio = prio; }
static void build_objects(void);
void MickeyCoopSkinHud(int on, int face, int face_x, int grey) { P.hud = on; P.face = face; P.face_x = face_x; P.grey = grey; build_objects(); }

/* HUD face (skin.ini `face = file.png`): P2's icon in the normal outfit,
 * drawn in the HUD frame coop.c builds (tile cols 23-24, rows 2-3). */
static uint8_t *s_face; static int s_face_w, s_face_h;

static void bbox(Sheet *sh, int f)
{
    int cx = (f % sh->cols) * S.cell_w, cy = (f / sh->cols) * S.cell_h;
    int x0 = S.cell_w, x1 = 0, y1 = 0;
    for (int y = 0; y < S.cell_h && cy + y < sh->h; y++)
        for (int x = 0; x < S.cell_w && cx + x < sh->w; x++)
            if (sh->px[((cy + y) * sh->w + cx + x) * 4 + 3] >= 128) {
                if (x < x0) x0 = x;
                if (x + 1 > x1) x1 = x + 1;
                if (y + 1 > y1) y1 = y + 1;
            }
    if (x1 <= x0) { x0 = 0; x1 = S.cell_w; y1 = S.cell_h; }
    sh->bx0[f] = x0; sh->bx1[f] = x1; sh->by1[f] = y1;
}

int MickeyCoopSkinLoad(const char *dir)
{
    char path[1024], line[512], sheet[MAX_COSTUMES][256] = { "" };
    snprintf(path, sizeof path, "%s/skin.ini", dir);
    FILE *fp = fopen(path, "r");
    if (!fp) { fprintf(stderr, "coop-skin: cannot open %s\n", path); return 0; }
    snprintf(s_skin_dir, sizeof s_skin_dir, "%s", dir);
    S.cell_w = 96; S.cell_h = 80;
    for (int i = 0; i < 256; i++) S.fmap[i] = -1;
    while (fgets(line, sizeof line, fp)) {
        char *c = strchr(line, ';'); if (c) *c = 0;
        char *eq = strchr(line, '='); if (!eq) continue;
        *eq = 0;
        char *k = line, *v = eq + 1;
        while (isspace((unsigned char)*k)) k++;
        for (char *e = k + strlen(k); e > k && isspace((unsigned char)e[-1]); ) *--e = 0;
        while (isspace((unsigned char)*v)) v++;
        for (char *e = v + strlen(v); e > v && isspace((unsigned char)e[-1]); ) *--e = 0;
        if (!strcmp(k, "sheet")) snprintf(sheet[0], sizeof sheet[0], "%s", v);
        else if (!strncmp(k, "sheet.", 6)) {
            int c = atoi(k + 6);
            if (c > 0 && c < MAX_COSTUMES) snprintf(sheet[c], sizeof sheet[c], "%s", v);
        }
        else if (!strcmp(k, "face")) {
            char fp[1024]; int comp;
            snprintf(fp, sizeof fp, "%s/%s", dir, v);
            s_face = stbi_load(fp, &s_face_w, &s_face_h, &comp, 4);
            if (!s_face) fprintf(stderr, "coop-skin: cannot load %s\n", fp);
        }
        else if (!strcmp(k, "cell")) sscanf(v, "%d %d", &S.cell_w, &S.cell_h);
        else if (!strcmp(k, "faces")) S.faces_left = !strcmp(v, "left");
        else if (!strcmp(k, "offset")) sscanf(v, "%d %d", &S.off_x, &S.off_y);
        else if (!strcmp(k, "default")) S.def_frame = atoi(v);
        else if (!strcmp(k, "map")) S.by_frame = !strcmp(v, "frame");
        else if (!strncmp(k, "frame.", 6)) S.fmap[atoi(k + 6) & 0xFF] = (int16_t)atoi(v);
        else if (!strncmp(k, "state.", 6)) {
            int st = (int)strtol(k + 6, NULL, 16) & 0xFF;
            SkinAnim *a = &S.anim[st];
            a->count = 0; a->hold = 8;
            for (char *t = strtok(v, " \t,"); t; t = strtok(NULL, " \t,")) {
                if (*t == '@') a->hold = atoi(t + 1) > 0 ? atoi(t + 1) : 8;
                else if (a->count < MAX_FRAMES) a->frames[a->count++] = (uint8_t)atoi(t);
            }
            S.has[st] = a->count > 0;
        }
    }
    fclose(fp);
    for (int c = 0; c < MAX_COSTUMES; c++) {
        Sheet *sh = &S.sh[c];
        if (!sheet[c][0]) continue;
        snprintf(path, sizeof path, "%s/%s", dir, sheet[c]);
        int comp;
        sh->px = stbi_load(path, &sh->w, &sh->h, &comp, 4);
        if (!sh->px) { fprintf(stderr, "coop-skin: cannot load %s\n", path); if (!c) return 0; continue; }
        sh->cols = sh->w / S.cell_w;
        sh->nframes = sh->cols * (sh->h / S.cell_h);
        if (sh->nframes > 512) sh->nframes = 512;
        for (int f = 0; f < sh->nframes; f++) bbox(sh, f);
        fprintf(stderr, "coop-skin: costume %d: %s %dx%d, %d frames\n", c, path, sh->w, sh->h, sh->nframes);
    }
    if (!S.sh[0].px) { fprintf(stderr, "coop-skin: no sheet\n"); return 0; }
    S.loaded = 1;
    return 1;
}

int MickeyCoopSkinActive(void) { return S.loaded; }
/* Start of a host frame: rebuild against the OAM that frame will show. */
static void skin_commit(void);
void MickeyCoopSkinRefresh(void) { if (S.loaded) { skin_commit(); build_objects(); } }
/* `face` as a 64x32 sheet of 16x16 icons: columns left to right = normal,
 * magician, firefighter, climber; top row worn (selected), bottom row grey
 * (not selected: picking / transforming). */
int MickeyCoopSkinFaceSheet(void) { return s_face && s_face_w >= 64 && s_face_h >= 32; }

/* Called once per simulated frame from the P2 draw hook. The position is
 * from this frame's camera, but the sprite buffer and scroll it goes with
 * reach the PPU only at the next NMI: hold it until then (commit at the next
 * MickeyCoopSkinRefresh), or she leads the field by one frame of camera
 * motion and jitters whenever P1 walks or jumps. */
static struct { int pend, valid, x, y, left, state, frame, costume, slot, blink, camx, camy; } Q;
static int s_camx, s_camy;              /* the camera P.x / P.y are relative to */
/* The camera (screen origin, $1DB5/$1DB9) the next latch is relative to. */
void MickeyCoopSkinCam(int cx, int cy) { Q.camx = cx; Q.camy = cy; }
/* o is P2's body: give the camera its position is relative to. */
int MickeyCoopSkinP2Cam(const PpuExtraObject *o, int *cx, int *cy);
void MickeyCoopSkinLatch(int valid, int screen_x, int screen_y, int face_left, int state, int frame, int costume, int slot, int blink)
{
    Q.pend = 1; Q.valid = valid; Q.x = screen_x; Q.y = screen_y; Q.left = face_left;
    Q.state = state; Q.frame = frame; Q.costume = costume; Q.slot = slot; Q.blink = blink;
}

static void skin_commit(void)
{
    if (!Q.pend) return;
    Q.pend = 0;
    s_camx = Q.camx; s_camy = Q.camy;
    int valid = Q.valid, screen_x = Q.x, screen_y = Q.y, face_left = Q.left;
    int state = Q.state, frame = Q.frame, costume = Q.costume, slot = Q.slot, blink = Q.blink;
    P.slot = slot & 0x7F; P.blink = blink; P.frames++;
    P.frame = frame & 0xFF;
    P.costume = costume >= 0 && costume < MAX_COSTUMES ? costume : 0;
    if (P.state != state) P.tick = 0; else P.tick++;
    P.valid = valid; P.x = screen_x; P.y = screen_y; P.left = face_left; P.state = state;
    static uint8_t warned[256];
    if (valid && S.loaded && !S.by_frame && !S.has[state & 0xFF] && !warned[state & 0xFF]) {
        warned[state & 0xFF] = 1;
        fprintf(stderr, "coop-skin: no frames for state.%02X (using default)\n", state & 0xFF);
    }
}



/* draw_frame hook: P2 and the HUD face are PPU extra objects now (see
 * build_objects), so this only copies the field and takes dev shots. */
int MickeyCoopDrawFrame(uint8_t *dst, size_t pitch, const uint8_t *field, int fw, int fh, double alpha)
{
    (void)alpha;
    for (int y = 0; y < fh; y++)
        memcpy(dst + (size_t)y * pitch, field + (size_t)y * fw * 4, (size_t)fw * 4);
    return 1;
}

/* Dev aid: MQ_COOP_SHOT_DIR=dir writes every 30th composed frame as BMP. */
int MickeyDevShotEnabled(void) { const char *d = getenv("MQ_COOP_SHOT_DIR"); return d && *d; }
void MickeyDevShot(const uint8_t *dst, size_t pitch, int fw, int fh)
{
    static int init, on, every = 30; static char dir[512]; static unsigned n;
    if (!init) {
        const char *d = getenv("MQ_COOP_SHOT_DIR"), *e = getenv("MQ_COOP_SHOT_EVERY");
        on = d && *d; if (on) snprintf(dir, sizeof dir, "%s", d);
        if (e && atoi(e) > 0) every = atoi(e);     /* MQ_COOP_SHOT_EVERY=1: every frame */
        init = 1;
    }
    if (!on || (n++ % (unsigned)every)) return;
    char path[600]; snprintf(path, sizeof path, "%s/shot_%05u.bmp", dir, n / (unsigned)every);
    FILE *f = fopen(path, "wb"); if (!f) return;
    uint32_t sz = 54 + (uint32_t)fw * fh * 4;
    uint8_t h[54] = { 'B','M' };
    memcpy(h + 2, &sz, 4); h[10] = 54; h[14] = 40;
    int32_t w = fw, hh = -fh; memcpy(h + 18, &w, 4); memcpy(h + 22, &hh, 4);
    h[26] = 1; h[28] = 32;
    fwrite(h, 1, 54, f);
    for (int y = 0; y < fh; y++) fwrite(dst + (size_t)y * pitch, 4, (size_t)fw, f);
    fclose(f);
}

/* P2 and her HUD face go to the PPU as extra objects (PpuSetExtraObjects):
 * they are composed at the OBJ stage like real sprites, so BG priority,
 * windows, colour math, master brightness (fades) and forced blank apply.
 * P2 takes the priority of P1's first sprite and sits behind every native
 * sprite (slot 127); the face is priority 3 in front. Pixels are RGB15,
 * bit 15 = opaque. */
#define P2_MAX_W 128
#define P2_MAX_H 128
static uint16_t s_p2px[P2_MAX_W * P2_MAX_H], s_facepx[16 * 16];


/* The HUD face is the one extra object that does not move with a camera. */
static uint16_t s_airpx[2][8 * 8 * 8];
int MickeyCoopSkinIsHud(const PpuExtraObject *o) { return o->pixels == s_facepx || o->pixels == s_airpx[0] || o->pixels == s_airpx[1]; }
int MickeyCoopSkinP2Cam(const PpuExtraObject *o, int *cx, int *cy)
{
    if (o->pixels != s_p2px) return 0;
    *cx = s_camx; *cy = s_camy;
    return 1;
}

static uint16_t rgb15(uint32_t r, uint32_t g, uint32_t b) { return (uint16_t)(0x8000 | r >> 3 | (g >> 3) << 5 | (b >> 3) << 10); }

/* P1's body in the PPU's OAM: the first run of palette-0 sprites on tiles
 * $00-$1F of the first name table (his dynamic tiles). Returns the last slot
 * of that run and its attribute byte, or -1. */
static int p1_last_slot(uint8_t *attr)
{
    if (!g_ppu) return -1;
    int last = -1;
    for (int s = 0; s < 128; s++) {
        uint16_t pos = g_ppu->oam[s * 2], ta = g_ppu->oam[s * 2 + 1];
        uint8_t y = (uint8_t)(pos >> 8), tile = (uint8_t)ta, a = (uint8_t)(ta >> 8);
        int body = y < 224 && tile < 0x20 && !(a & 0x0F);
        if (body) { last = s; *attr = a; }
        else if (last >= 0) break;
    }
    return last;
}

static int build_p2(PpuExtraObject *o)
{
    int f = S.def_frame;
    const SkinAnim *a = &S.anim[P.state & 0xFF];
    /* A costume sheet follows that costume's own frame table, 1:1; the
     * frame.NN overrides belong to the normal sheet. */
    const Sheet *sh = S.sh[P.costume].px ? &S.sh[P.costume] : &S.sh[0];
    if (S.by_frame) f = (sh == &S.sh[0] && S.fmap[P.frame] >= 0) ? S.fmap[P.frame] : P.frame;
    else if (S.has[P.state & 0xFF]) f = a->frames[(P.tick / (unsigned)a->hold) % (unsigned)a->count];
    if (f < 0 || f >= sh->nframes) f = S.def_frame < sh->nframes ? S.def_frame : 0;
    int cx = (f % sh->cols) * S.cell_w, cy = (f / sh->cols) * S.cell_h;
    int x0 = sh->bx0[f], x1 = sh->bx1[f], y1 = sh->by1[f];
    int w = x1 - x0, h = y1;
    if (w > P2_MAX_W) w = P2_MAX_W;
    if (h > P2_MAX_H) h = P2_MAX_H;
    if (w <= 0 || h <= 0) return 0;
    if (P.blink && (P.frames & 2)) return 0;       /* invulnerable: blink like Mickey */
    int flip = P.left != S.faces_left;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            int u = flip ? (x0 + w - 1 - x) : (x0 + x);
            const uint8_t *p = sh->px + ((size_t)(cy + y) * sh->w + cx + u) * 4;
            s_p2px[y * w + x] = p[3] < 128 ? 0 : rgb15(p[0], p[1], p[2]);
        }
    uint8_t attr = g_ram[0xFA83], sy = g_ram[0xFA81];      /* P1's first sprite */
    int last = p1_last_slot(&attr);
    if (last >= 0) sy = 0;
    memset(o, 0, sizeof *o);
    o->x = P.x + S.off_x - (x1 - x0) / 2;
    o->y = P.y + S.off_y - y1;
    o->width = (uint16_t)w; o->height = (uint16_t)h; o->stride = (uint16_t)w;
    /* P1's own body priority (coop.c reads it from his sprites). The first
     * sprite of the buffer is not always his: in the 1-1 cutscene it had
     * priority 1, so she went behind BG1 and showed only through the
     * wizard's colour math (OBJ on the subscreen, added to BG1). */
    o->priority = last >= 0 ? (attr >> 4) & 3 : s_prio >= 0 ? (uint8_t)s_prio : sy < 224 ? (attr >> 4) & 3 : 2;
    /* Right behind P1's last body sprite in the OAM being shown (order 1 ties
     * after his slot, before the next native sprite): behind all of Mickey,
     * in front of what is drawn after him (the item she holds). The slot
     * from the buffer being built was a frame ahead of that OAM, so when the
     * sprite count before Mickey changed she landed among his pieces. */
    o->oamSlot = (uint8_t)(last >= 0 ? last : P.slot); o->order = 1;
    o->pixels = s_p2px;
    return 1;
}

/* P2's HUD icon in the normal outfit: the skin's `face` PNG (else the head
 * of sheet frame 0), 16x16 inside her HUD frame; grey while she transforms. */
static int build_face(PpuExtraObject *o)
{
    const uint8_t *src = s_face; int sw0 = s_face_w, sh0 = s_face_h, ox = 0, oy = 0, side = s_face_w;
    if (!src) {
        const Sheet *sh = &S.sh[0];
        if (!sh->px) return 0;
        int x0 = sh->bx0[0], x1 = sh->bx1[0], y0 = -1;
        for (int y = 0; y < S.cell_h && y0 < 0; y++)
            for (int x = x0; x < x1; x++)
                if (sh->px[((size_t)y * sh->w + x) * 4 + 3] >= 128) { y0 = y; break; }
        if (y0 < 0) return 0;
        src = sh->px; sw0 = sh->w; sh0 = sh->h;
        side = (x1 - x0) * 3 / 4; ox = (x0 + x1) / 2 - side / 2; oy = y0;
    }
    int sheet = MickeyCoopSkinFaceSheet();
    if (sheet) { side = 16; ox = ((P.face - 1) & 3) * 16; oy = P.grey ? 16 : 0; }
    if (side <= 0) return 0;
    for (int y = 0; y < 16; y++)
        for (int x = 0; x < 16; x++) {
            int u = ox + x * side / 16, v = oy + y * side / 16;
            uint16_t c = 0;
            if (u >= 0 && u < sw0 && v >= 0 && v < sh0) {
                const uint8_t *p = src + ((size_t)v * sw0 + u) * 4;
                if (p[3] >= 128) {
                    uint32_t r = p[0], g = p[1], b = p[2];
                    if (P.grey && !sheet) r = g = b = (r * 30 + g * 59 + b * 11) / 100 / 2 + 32;
                    c = rgb15(r, g, b);
                }
            }
            s_facepx[y * 16 + x] = c;
        }
    memset(o, 0, sizeof *o);
    o->x = P.face_x; o->y = 8;
    o->width = o->height = o->stride = 16;
    o->priority = 3; o->oamSlot = 0; o->order = 1;
    o->pixels = s_facepx;
    return 1;
}

/* Respawn balloon (coop.c): the player is hidden and the balloon takes his
 * place, about his size, with his normal-outfit face in the middle, a knot
 * and a short string. (x, y) = the player's feet. P1 red, P2 pink. */
#define BAL_W 32
#define BAL_H 48
#define BAL_BODY 36                         /* rows of the round part */
static uint16_t s_balpx[2][BAL_W * BAL_H];
static struct { int on, x, y, blink; } s_bal[2];
static unsigned s_bal_tick;

/* Mickey's HUD face from VRAM: BG3 (2bpp) tiles $6C $6D / $7C $7D,
 * palette 0 (coop.c kIcon[0]). 0 = transparent. */
static int mickey_face(uint16_t *dst)
{
    if (!g_ppu) return 0;
    uint16_t base = (uint16_t)PPU_bgTileAdr(g_ppu, 2);
    int any = 0;
    for (int y = 0; y < 16; y++)
        for (int x = 0; x < 16; x++) {
            int tile = 0x6C + (y >> 3) * 0x10 + (x >> 3);
            uint16_t w = g_ppu->vram[(uint16_t)(base + tile * 8 + (y & 7)) & 0x7FFF];
            int b = 7 - (x & 7);
            int c = ((w >> b) & 1) | (((w >> (8 + b)) & 1) << 1);
            dst[y * 16 + x] = c ? (uint16_t)(g_ppu->cgram[c] | 0x8000) : 0;
            any |= c;
        }
    return any;
}

/* Minnie's normal-outfit face, as the HUD draws it (build_face). */
static int minnie_face(uint16_t *dst)
{
    const uint8_t *src = s_face; int sw0 = s_face_w, sh0 = s_face_h, ox = 0, oy = 0, side = s_face_w;
    if (!src) {
        const Sheet *sh = &S.sh[0];
        if (!sh->px) return 0;
        int x0 = sh->bx0[0], x1 = sh->bx1[0], y0 = -1;
        for (int y = 0; y < S.cell_h && y0 < 0; y++)
            for (int x = x0; x < x1; x++)
                if (sh->px[((size_t)y * sh->w + x) * 4 + 3] >= 128) { y0 = y; break; }
        if (y0 < 0) return 0;
        src = sh->px; sw0 = sh->w; sh0 = sh->h;
        side = (x1 - x0) * 3 / 4; ox = (x0 + x1) / 2 - side / 2; oy = y0;
    }
    if (MickeyCoopSkinFaceSheet()) side = 16;
    if (side <= 0) return 0;
    for (int y = 0; y < 16; y++)
        for (int x = 0; x < 16; x++) {
            int u = ox + x * side / 16, v = oy + y * side / 16;
            uint16_t c = 0;
            if (u >= 0 && u < sw0 && v >= 0 && v < sh0) {
                const uint8_t *p = src + ((size_t)v * sw0 + u) * 4;
                if (p[3] >= 128) c = rgb15(p[0], p[1], p[2]);
            }
            dst[y * 16 + x] = c;
        }
    return 1;
}

static void balloon_pixels(int idx)
{
    static const uint8_t body[2][3] = { { 0xE8, 0x30, 0x30 }, { 0xF8, 0x70, 0xC0 } };
    const uint8_t *c = body[idx & 1];
    uint16_t fill = rgb15(c[0], c[1], c[2]);
    uint16_t dark = rgb15(c[0] * 2 / 3, c[1] * 2 / 3, c[2] * 2 / 3);
    uint16_t line = rgb15(0x30, 0x18, 0x18);
    uint16_t shine = rgb15(0xFF, 0xF0, 0xF0);
    uint16_t *px = s_balpx[idx & 1];
    memset(px, 0, sizeof s_balpx[0]);
    const float rx = BAL_W / 2.0f, ry = BAL_BODY / 2.0f;
    for (int y = 0; y < BAL_BODY; y++)
        for (int x = 0; x < BAL_W; x++) {
            float dx = (x + 0.5f - rx) / (rx - 0.5f), dy = (y + 0.5f - ry) / ry;
            float d = dx * dx + dy * dy;
            if (d > 1.0f) continue;
            uint16_t v = d > 0.86f ? line : (dx + dy > 0.75f ? dark : fill);
            px[y * BAL_W + x] = v;
        }
    for (int i = 0; i < 4; i++) {                                   /* shine */
        px[(5 + i) * BAL_W + 7] = px[(5 + i) * BAL_W + 8] = shine;
        if (i < 3) px[5 * BAL_W + 9 + i] = shine;
    }
    /* the face, in the middle of the round part */
    uint16_t face[256];
    int ok = idx == 1 && MickeyCoopSkinActive() ? minnie_face(face) : mickey_face(face);
    if (ok) {
        int fx = (BAL_W - 16) / 2, fy = (BAL_BODY - 16) / 2;
        for (int y = 0; y < 16; y++)
            for (int x = 0; x < 16; x++)
                if (face[y * 16 + x]) px[(fy + y) * BAL_W + fx + x] = face[y * 16 + x];
    }
    int k = BAL_BODY, m = BAL_W / 2;
    px[k * BAL_W + m - 1] = px[k * BAL_W + m] = dark;               /* knot */
    for (int i = -2; i < 2; i++) px[(k + 1) * BAL_W + m + i] = dark;
    for (int y = k + 2; y < BAL_H; y++)                             /* string */
        px[y * BAL_W + m + ((y / 3) & 1)] = line;
}

void MickeyCoopBalloon(int idx, int on, int sx, int sy, int blink)
{
    idx &= 1;
    if (!on && !s_bal[idx].on) return;
    if (idx == 0) s_bal_tick++;
    s_bal[idx].on = on; s_bal[idx].x = sx; s_bal[idx].y = sy; s_bal[idx].blink = blink;
    build_objects();
}

static int build_balloon(PpuExtraObject *o, int idx)
{
    if (!s_bal[idx].on) return 0;
    if (s_bal[idx].blink && (s_bal_tick & 4)) return 0;
    balloon_pixels(idx);                    /* the face's VRAM / palette can change */
    memset(o, 0, sizeof *o);
    o->x = s_bal[idx].x - BAL_W / 2;
    o->y = s_bal[idx].y - BAL_H + 8;        /* round part over the body, string below the feet */
    o->width = BAL_W; o->height = BAL_H; o->stride = BAL_W;
    o->priority = 2; o->oamSlot = 0; o->order = 2;
    o->pixels = s_balpx[idx];
    return 1;
}

/* World-map follower (coop.c map_frame): Minnie repeats Mickey's map
 * sprite piece by piece. map/minnie_<costume>.png has the same layout as
 * that costume's 32-tile block of Mickey's map tiles (map/mickey_*.png,
 * 128x16: 16 tiles a row, 16x16 pieces span t, t+1, t+16, t+17); any whole
 * multiple of that size works (drawn back at 1x). */
typedef struct { int16_t x, y; uint8_t tile, flags; } MapPiece;
#define MAP_PIECES 8
static struct { int on, x, y, costume, n; MapPiece p[MAP_PIECES]; } s_map;
static uint8_t *s_mapsheet[4]; static int s_map_w[4], s_map_h[4], s_map_tried;
#define MAP_PX 48
static uint16_t s_mappx[MAP_PX * MAP_PX];

void MickeyCoopMapPieces(int n, const MapPiece *p)
{
    if (n > MAP_PIECES) n = MAP_PIECES;
    s_map.n = n;
    memcpy(s_map.p, p, (size_t)n * sizeof *p);
}

void MickeyCoopMapLatch(int on, int x, int y, int pose, int flip, int costume)
{
    (void)pose; (void)flip;
    if (!on && !s_map.on) return;
    s_map.on = on; s_map.x = x; s_map.y = y; s_map.costume = costume & 3;
    build_objects();
}

static int build_map(PpuExtraObject *o)
{
    if (!s_map.on || !s_skin_dir[0] || !s_map.n) return 0;
    if (!s_map_tried) {
        static const char *names[4] = { "normal", "magician", "firefighter", "climber" };
        for (int c = 0; c < 4; c++) {
            char path[700]; int comp;
            snprintf(path, sizeof path, "%s/map/minnie_%s.png", s_skin_dir, names[c]);
            s_mapsheet[c] = stbi_load(path, &s_map_w[c], &s_map_h[c], &comp, 4);
            if (s_mapsheet[c] && (s_map_w[c] % 128 || s_map_h[c] < (s_map_w[c] / 128) * 16)) {
                fprintf(stderr, "coop skin: %s must be 128x16 (or a multiple)\n", path);
                stbi_image_free(s_mapsheet[c]); s_mapsheet[c] = NULL;
            }
        }
        s_map_tried = 1;
    }
    int c = s_mapsheet[s_map.costume] ? s_map.costume : 0;
    const uint8_t *sh = s_mapsheet[c];
    if (!sh) return 0;
    int sw = s_map_w[c], sc = sw / 128;
    int bx0 = 999, by0 = 999, bx1 = -999, by1 = -999;
    for (int i = 0; i < s_map.n; i++) {
        int sz = (s_map.p[i].flags & 1) ? 16 : 8;
        if (s_map.p[i].x < bx0) bx0 = s_map.p[i].x;
        if (s_map.p[i].y < by0) by0 = s_map.p[i].y;
        if (s_map.p[i].x + sz > bx1) bx1 = s_map.p[i].x + sz;
        if (s_map.p[i].y + sz > by1) by1 = s_map.p[i].y + sz;
    }
    int w = bx1 - bx0, h = by1 - by0;
    if (w <= 0 || h <= 0 || w > MAP_PX || h > MAP_PX) return 0;
    memset(s_mappx, 0, sizeof s_mappx);
    for (int i = s_map.n - 1; i >= 0; i--) {      /* lower OAM index on top */
        const MapPiece *q = &s_map.p[i];
        int sz = (q->flags & 1) ? 16 : 8, hf = q->flags & 0x40, vf = q->flags & 0x80;
        int tx = (q->tile & 15) * 8, ty = ((q->tile >> 4) & 1) * 8;
        for (int y = 0; y < sz; y++)
            for (int x = 0; x < sz; x++) {
                int u = tx + (hf ? sz - 1 - x : x), v = ty + (vf ? sz - 1 - y : y);
                if (u >= 128 || v >= 16) continue;
                const uint8_t *px = sh + ((size_t)(v * sc) * sw + (size_t)u * sc) * 4;
                if (px[3] < 128) continue;
                s_mappx[(q->y - by0 + y) * w + (q->x - bx0 + x)] = rgb15(px[0], px[1], px[2]);
            }
    }
    memset(o, 0, sizeof *o);
    o->x = s_map.x + bx0; o->y = s_map.y + by0;
    o->width = (uint16_t)w; o->height = (uint16_t)h; o->stride = (uint16_t)w;
    o->priority = 3; o->oamSlot = 127; o->order = 1;
    o->pixels = s_mappx;
    return 1;
}

/* Air left under water (coop.c air_frame): n of the game's small drowning
 * bubbles (OBJ tile $8C, 8x8, from VRAM; OBJ palette 3, read from the ROM
 * at $1F:E646 so it does not depend on what CGRAM holds), in a row from
 * (x, y) towards dir; the last one blinks when it is the last. */
static struct { int on, x, y, n, dir, blink; } s_air[2];
static unsigned s_air_tick;
void MickeyCoopAir(int idx, int on, int x, int y, int n, int dir, int blink)
{
    idx &= 1;
    if (!on && !s_air[idx].on) return;
    if (n > 8) n = 8;
    s_air[idx].on = on && n > 0; s_air[idx].x = x; s_air[idx].y = y; s_air[idx].n = n;
    s_air[idx].dir = dir; s_air[idx].blink = blink;
    if (idx == 0) s_air_tick++;
    build_objects();
}

static int build_air(PpuExtraObject *o, int idx)
{
    if (!s_air[idx].on || !g_ppu || !g_rom) return 0;
    int n = s_air[idx].n;
    if (s_air[idx].blink && (s_air_tick & 8)) n--;
    if (n <= 0) return 0;
    uint16_t tile[64];
    unsigned base = ((unsigned)(g_ppu->obsel & 7) << 13) + 0x8C * 16;
    const uint8_t *pal = g_rom + 0xFE646;             /* colours 1-15 */
    for (int y = 0; y < 8; y++) {
        uint16_t a = g_ppu->vram[(base + y) & 0x7FFF], b = g_ppu->vram[(base + 8 + y) & 0x7FFF];
        for (int x = 0; x < 8; x++) {
            int bit = 7 - x;
            int c = ((a >> bit) & 1) | ((a >> (bit + 8)) & 1) << 1 | ((b >> bit) & 1) << 2 | ((b >> (bit + 8)) & 1) << 3;
            tile[y * 8 + x] = c ? (uint16_t)(0x8000 | ((pal[(c - 1) * 2] | pal[(c - 1) * 2 + 1] << 8) & 0x7FFF)) : 0;
        }
    }
    int w = n * 8;
    uint16_t *px = s_airpx[idx];
    for (int i = 0; i < n; i++)
        for (int y = 0; y < 8; y++) memcpy(px + y * w + i * 8, tile + y * 8, 16);
    memset(o, 0, sizeof *o);
    o->x = s_air[idx].dir < 0 ? s_air[idx].x + 8 - w : s_air[idx].x;
    o->y = s_air[idx].y;
    o->width = (uint16_t)w; o->height = 8; o->stride = (uint16_t)w;
    o->priority = 3; o->oamSlot = 0; o->order = 1;
    o->pixels = px;
    return 1;
}

#define FX_EXTRA 64
#define VB_EXTRA 96
static PpuExtraObject s_all[7 + FX_EXTRA + VB_EXTRA];
static const PpuExtraObject *s_fxo; static size_t s_fxn;
static const PpuExtraObject *s_vbo; static size_t s_vbn;
static void build_objects(void);

/* Virtual-block sprites (coop_vblk.c), at the NMI. */
void MickeyCoopVblkObjects(const PpuExtraObject *o, size_t n)
{
    s_vbo = o; s_vbn = n > VB_EXTRA ? VB_EXTRA : n;
    build_objects();
}

/* P2's costume effects (coop.c on_build_end): sprites redrawn from her tiles. */
void MickeyCoopFxObjects(const PpuExtraObject *o, size_t n)
{
    s_fxo = o; s_fxn = n > FX_EXTRA ? FX_EXTRA : n;
    build_objects();
}

static void build_objects(void)
{
    size_t n = 0;
    if (S.loaded && P.valid && build_p2(&s_all[n])) n++;
    if (S.loaded && P.hud && P.face && build_face(&s_all[n])) n++;
    for (int i = 0; i < 2; i++) if (build_balloon(&s_all[n], i)) n++;
    if (build_map(&s_all[n])) n++;
    for (int i = 0; i < 2; i++) if (build_air(&s_all[n], i)) n++;
    for (size_t i = 0; s_fxo && i < s_fxn; i++) s_all[n++] = s_fxo[i];
    for (size_t i = 0; s_vbo && i < s_vbn; i++) s_all[n++] = s_vbo[i];
    if (g_ppu) PpuSetExtraObjects(g_ppu, n ? s_all : NULL, n);
}
