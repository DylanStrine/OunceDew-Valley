// SPDX-License-Identifier: MIT
//
// The boot splash: a picture with a status line, instead of a black screen while the runtime,
// SMAPI and the mods load.
//
// Two parts, because the screen changes hands:
//  - from the start of main until MonoGame creates its window, a thread draws into libnx's
//    framebuffer on the default window ("Starting up", with dots that move). splash_stop()
//    gives the window back (mg_SDL_CreateWindow calls it first, so SDL's EGL surface can take it).
//  - as soon as MonoGame's window exists, a throwaway GL context draws the picture into it
//    (splash_window_frame), so there's no black gap while the game sets up;
//  - once MonoGame has its GL context, splash_gl_frame() shows one frame of the same picture
//    ("Loading mods and game content"), which stays up until the game draws its first frame.
// The picture and texts are in splash_data.h (tools/make_splash.py). no_splash.txt in the app
// folder turns it off.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <switch.h>
#include <zlib.h>
#include <malloc.h>
#include <math.h>
#include <sys/stat.h>
#include <EGL/egl.h>
#include <pthread.h>

#ifdef HOST_APP_STARDEW
// splash_data.h is made from your own picture (tools/make_splash.py) and is not in the
// repository; without it the plain default is used.
#if __has_include("splash_data.h")
#include "splash_data.h"
#else
#include "splash_data_default.h"
#endif
#include "splash_sound.h"
#include "boot_progress.h"
#include "xnb.h"

// Unless the header is a picture of your own (SPLASH_PICTURE), the loading screen is water: the
// game's own water tile, read at start-up from your copy of the game on the SD card
// (Content/Maps/summer_beach.xnb, the 16x16 tile at WATER_X, WATER_Y), so no game art is part of
// this program. A tile in splash_data.h (make_splash.py --tile) is the fallback if that can't be
// read; with neither, the plain background shows.
#ifdef SPLASH_TILED
#define SPLASH_HAS_TILE 1
#endif
#ifndef SPLASH_PICTURE
#ifndef SPLASH_TILED
#define SPLASH_TILED 1
#endif
#endif
#define WATER_XNB "sdmc:/switch/stardew/Content/Maps/summer_beach.xnb"
#define WATER_X 144
#define WATER_Y 0
#define WATER_SRC 16
#ifndef SPLASH_TILE_PX
#define SPLASH_TILE_PX 4
#endif
#ifndef SPLASH_TILE_W
#define SPLASH_TILE_W (WATER_SRC * SPLASH_TILE_PX)
#define SPLASH_TILE_H (WATER_SRC * SPLASH_TILE_PX)
#endif
#ifndef SPLASH_ART_W
#define SPLASH_ART_X0 0
#define SPLASH_ART_W 0
#endif
#ifndef SPLASH_GRAD_FROM
#define SPLASH_GRAD_FROM 0x00a2ff
#define SPLASH_GRAD_TO 0x2b4288
#define SPLASH_GRAD_DEG 40
#endif

typedef struct { const unsigned char *z; size_t zsize; int w, h; unsigned char *mask; const char *words; unsigned char *art; int art_w; } Text;
static Text g_texts[3] = {
    {splash_text0_z, sizeof splash_text0_z, SPLASH_TEXT0_W, SPLASH_TEXT0_H, NULL, "Starting up"},
    {splash_text1_z, sizeof splash_text1_z, SPLASH_TEXT1_W, SPLASH_TEXT1_H, NULL, "Loading mods and game content"},
    {splash_text2_z, sizeof splash_text2_z, SPLASH_TEXT2_W, SPLASH_TEXT2_H, NULL, "Loading game content"},
};
static unsigned char *g_bg; // RGB
#ifdef SPLASH_TILED
// A tile repeated around the picture, moving slowly upward (tools/make_splash.py --tile).
// The tile is see-through, over a background gradient fixed to the screen; both are mixed on the
// CPU each frame (the GL path uploads the result). Gradient defaults are in tools/make_splash.py.
static unsigned char *g_tile; // RGBA (colour premultiplied), SPLASH_TILE_W x SPLASH_TILE_H
static u32 *g_tile32;         // the same as rgba() pixels
static u32 *g_grad;           // the gradient per splash pixel
static u32 *g_grad_k;         // the same scaled by (255 - alpha)/255 when g_tile_alpha >= 0 (the fast path)
// Things scattered in the water under the ripples (tools/make_splash.py --stuff), tinted by the
// gradient: per water pixel a brightness factor for the gradient, 128 = unchanged. The field
// repeats every FIELD_W x FIELD_H splash pixels of water and moves (and wobbles) with it.
#define FIELD_W STAGGER_W
#define FIELD_H 1536
static unsigned char *g_field;
static int g_tile_alpha;      // the tile's alpha if it's the same everywhere, else -1
#define STAGGER_COLS (SPLASH_TILE_H / SPLASH_TILE_PX)
#define STAGGER_W (SPLASH_TILE_W * STAGGER_COLS)
#define TILE_SPEED 14 // splash pixels a second, upward
#define TILE_SPEED_X 5 // and to the left
#endif
#define BAND_H 112 // the darker band at the bottom, with the text and the bar
static int g_smapi;

static Framebuffer g_fb;
static u32 g_fb_w, g_fb_h, g_win_w, g_win_h;
static u32 *g_canvas; // the splash at SPLASH_W x SPLASH_H, scaled into the framebuffer
static Thread g_thread;
static void *g_stack;
static volatile int g_stop;
static int g_running;
static u64 g_anim_start; // the dots' clock, shared by both animations so they carry on smoothly

#ifdef SPLASH_TILED
static u64 stuff_hash(u64 v)
{
    v = (v + 1) * 0x9E3779B97F4A7C15ull;
    v ^= v >> 31; v *= 0x94D049BB133111EBull; v ^= v >> 29;
    return v;
}
// The things in the water: 16x16 sprites from the game's spring outdoors tilesheet (rocks,
// pebbles, a bottle, specks), read from your copy of the game like the water tile; else any in
// splash_data.h (make_splash.py --stuff).
#define STUFF_XNB "sdmc:/switch/stardew/Content/Maps/spring_outdoorsTileSheet.xnb"
#define STUFF_SRC 16
#define STUFF_MAX 8
static const int k_stuff_rects[][2] = {{352, 1072}, {384, 1056}, {384, 960}, {368, 1072}};
#ifndef SPLASH_STUFF_CHANCE
#define SPLASH_STUFF_CHANCE 115 // of 256: how many 256x256 cells get one
#endif
// Scatters the sprites (one picked at random each time) sparingly over the field: in a few of a
// grid of cells (so they never overlap), at a random spot in the cell, sometimes mirrored. A
// sprite pixel becomes a factor for the gradient there: its brightness (the brightest pixel a bit
// brighter than the gradient), mixed by its alpha with "unchanged". spr: n sprites, RGBA with
// straight (not premultiplied) colour.
#define STUFF_CELL 256
static void build_field(const unsigned char *spr, int n)
{
    enum { SW = STUFF_SRC, SH = STUFF_SRC };
    unsigned char fac[STUFF_MAX][SW * SH];
    for (int k = 0; k < n; k++) {
        const unsigned char *sp = spr + (size_t)k * SW * SH * 4;
        double lmax = 0.01;
        for (int i = 0; i < SW * SH; i++)
            if (sp[i * 4 + 3] == 255) {
                double l = (0.299 * sp[i * 4] + 0.587 * sp[i * 4 + 1] + 0.114 * sp[i * 4 + 2]) / 255.0;
                if (l > lmax) lmax = l;
            }
        for (int i = 0; i < SW * SH; i++) {
            double a = sp[i * 4 + 3] / 255.0;
            double l = (0.299 * sp[i * 4] + 0.587 * sp[i * 4 + 1] + 0.114 * sp[i * 4 + 2]) / 255.0 / lmax * 1.25;
            double f = 1.0 - a + a * l;
            fac[k][i] = sp[i * 4 + 3] == 0 ? 128 : (unsigned char)(f * 128.0 > 255.0 ? 255 : lround(f * 128.0));
        }
    }
    const int pw = SW * SPLASH_TILE_PX, ph = SH * SPLASH_TILE_PX;
    int placed = 0;
    for (int cy = 0; cy < FIELD_H / STUFF_CELL; cy++)
        for (int cx = 0; cx < FIELD_W / STUFF_CELL; cx++) {
            u64 h = stuff_hash((u64)cy * 131 + cx);
            if ((h & 0xFF) >= SPLASH_STUFF_CHANCE)
                continue;
            int ox = cx * STUFF_CELL + (int)((h >> 8) % (STUFF_CELL - pw));
            int oy = cy * STUFF_CELL + (int)((h >> 24) % (STUFF_CELL - ph));
            int flip = (h >> 40) & 1;
            const unsigned char *fk = fac[(h >> 41) % (u64)n];
            for (int y = 0; y < ph; y++)
                for (int x = 0; x < pw; x++) {
                    int sx = x / SPLASH_TILE_PX, sy = y / SPLASH_TILE_PX;
                    if (flip) sx = SW - 1 - sx;
                    unsigned char f = fk[sy * SW + sx];
                    if (f != 128)
                        g_field[(size_t)(oy + y) * FIELD_W + ox + x] = f;
                }
            placed++;
        }
    fprintf(stderr, "splash: %d things scattered in the water\n", placed);
}

static void load_stuff(void)
{
    static unsigned char spr[STUFF_MAX * STUFF_SRC * STUFF_SRC * 4];
    const int count = (int)(sizeof k_stuff_rects / sizeof k_stuff_rects[0]);
    unsigned char *sheet = NULL;
    int w = 0, h = 0;
    char why[96];
    u64 t0 = armGetSystemTick();
    if (xnb_load_texture(STUFF_XNB, &sheet, &w, &h, why, sizeof why)) {
        int ok = 1;
        for (int k = 0; k < count && ok; k++) {
            int x0 = k_stuff_rects[k][0], y0 = k_stuff_rects[k][1];
            if (x0 + STUFF_SRC > w || y0 + STUFF_SRC > h) { ok = 0; break; }
            for (int y = 0; y < STUFF_SRC; y++)
                for (int x = 0; x < STUFF_SRC; x++) {
                    const unsigned char *c = sheet + ((size_t)(y0 + y) * w + x0 + x) * 4;
                    unsigned char *d = spr + (((size_t)k * STUFF_SRC + y) * STUFF_SRC + x) * 4;
                    unsigned a = c[3]; // premultiplied in the game's files: back to straight colour
                    d[0] = a ? (unsigned char)(c[0] * 255 / a > 255 ? 255 : c[0] * 255 / a) : 0;
                    d[1] = a ? (unsigned char)(c[1] * 255 / a > 255 ? 255 : c[1] * 255 / a) : 0;
                    d[2] = a ? (unsigned char)(c[2] * 255 / a > 255 ? 255 : c[2] * 255 / a) : 0;
                    d[3] = (unsigned char)a;
                }
        }
        free(sheet);
        if (ok) {
            fprintf(stderr, "splash: water things from spring_outdoorsTileSheet.xnb in %.0f ms\n", armTicksToNs(armGetSystemTick() - t0) / 1e6);
            build_field(spr, count);
            return;
        }
        snprintf(why, sizeof why, "it's only %dx%d", w, h);
    }
    fprintf(stderr, "splash: no water things from spring_outdoorsTileSheet.xnb (%s)\n", why);
#if defined(SPLASH_STUFF) && SPLASH_STUFF_W == STUFF_SRC && SPLASH_STUFF_H == STUFF_SRC
    uLongf n = sizeof spr;
    int hn = SPLASH_STUFF < STUFF_MAX ? SPLASH_STUFF : STUFF_MAX;
    unsigned char *all = malloc((size_t)SPLASH_STUFF * STUFF_SRC * STUFF_SRC * 4);
    n = (uLongf)SPLASH_STUFF * STUFF_SRC * STUFF_SRC * 4;
    if (all && uncompress(all, &n, splash_stuff_z, sizeof splash_stuff_z) == Z_OK) {
        memcpy(spr, all, (size_t)hn * STUFF_SRC * STUFF_SRC * 4);
        build_field(spr, hn);
    }
    free(all);
#endif
}
#endif

#ifdef SPLASH_TILED
// The water tile into g_tile (SPLASH_TILE_W x SPLASH_TILE_H, RGBA premultiplied): the game's,
// enlarged with hard pixel edges, else the one in splash_data.h.
static int load_water_tile(void)
{
    static int logged;
    unsigned char *sheet = NULL;
    int w = 0, h = 0;
    char why[96];
    u64 t0 = armGetSystemTick();
    if (SPLASH_TILE_W == WATER_SRC * SPLASH_TILE_PX && SPLASH_TILE_H == WATER_SRC * SPLASH_TILE_PX &&
        xnb_load_texture(WATER_XNB, &sheet, &w, &h, why, sizeof why)) {
        if (w >= WATER_X + WATER_SRC && h >= WATER_Y + WATER_SRC) {
            for (int y = 0; y < SPLASH_TILE_H; y++)
                for (int x = 0; x < SPLASH_TILE_W; x++)
                    memcpy(g_tile + ((size_t)y * SPLASH_TILE_W + x) * 4,
                           sheet + ((size_t)(WATER_Y + y / SPLASH_TILE_PX) * w + WATER_X + x / SPLASH_TILE_PX) * 4, 4);
            free(sheet);
            if (!logged++)
                fprintf(stderr, "splash: water tile from summer_beach.xnb (%dx%d) in %.0f ms\n", w, h, armTicksToNs(armGetSystemTick() - t0) / 1e6);
            return 1;
        }
        snprintf(why, sizeof why, "it's only %dx%d", w, h);
        free(sheet);
    } else if (SPLASH_TILE_W != WATER_SRC * SPLASH_TILE_PX || SPLASH_TILE_H != WATER_SRC * SPLASH_TILE_PX) {
        snprintf(why, sizeof why, "splash_data.h's tile isn't 16x16");
    }
    if (!logged++)
        fprintf(stderr, "splash: no water tile from summer_beach.xnb (%s)\n", why);
#ifdef SPLASH_HAS_TILE
    uLongf tn = SPLASH_TILE_W * SPLASH_TILE_H * 4;
    return uncompress(g_tile, &tn, splash_tile_z, sizeof splash_tile_z) == Z_OK;
#else
    return 0;
#endif
}
#endif

// The status texts in the font of the game's menus, and the progress bar's look (boot_progress.c), both
// from your copy of the game like the water. Without them: the texts in splash_data.h and a plain bar.
#define FONT_XNB "sdmc:/switch/stardew/Content/Fonts/SpriteFont1.xnb"
#define CURSORS_XNB "sdmc:/switch/stardew/Content/LooseSprites/Cursors.xnb"
#define FONT_SRC 3 // the font's pixels are this big in its picture
#define FONT_PX 2  // and on the splash: 3 on a 1080p screen, as in the game
#define FONT_H 34

// Writes a text (at *width pixels a row, FONT_H rows), or only measures it if out is NULL.
static void write_text(const XnbFont *font, const char *words, unsigned char *out, int *width)
{
    float x = 0;
    for (const char *c = words; *c; c++) {
        const XnbLetter *l = &font->letters[*c - 32];
        x += c == words ? (l->before > 0 ? l->before : 0) : font->spacing + l->before;
        int left = (int)lround((x + l->left) * FONT_PX / FONT_SRC), top = l->top * FONT_PX / FONT_SRC;
        for (int y = 0; out && y < l->h / FONT_SRC * FONT_PX; y++)
            for (int k = 0; k < l->w / FONT_SRC * FONT_PX; k++) {
                // the middle of the font's pixel
                int sx = l->x + k / FONT_PX * FONT_SRC + 1, sy = l->y + y / FONT_PX * FONT_SRC + 1;
                unsigned char a = font->alpha[(size_t)sy * font->width + sx];
                if (a && left + k >= 0 && left + k < *width && top + y < FONT_H)
                    out[(size_t)(top + y) * *width + left + k] = a;
            }
        x += l->wide + l->after;
    }
    if (!out)
        *width = (int)ceil(x * FONT_PX / FONT_SRC);
}

static void load_lettering(void)
{
    u64 t0 = armGetSystemTick();
    char why[96];
    XnbFont font;
    if (!xnb_load_font(FONT_XNB, &font, why, sizeof why))
        fprintf(stderr, "splash: no lettering from SpriteFont1.xnb (%s)\n", why);
    else
        for (int i = 0; i < 3; i++) {
            Text *t = &g_texts[i];
            write_text(&font, t->words, NULL, &t->art_w);
            t->art = t->art_w > 0 && t->art_w < SPLASH_W - 60 ? calloc((size_t)t->art_w, FONT_H) : NULL;
            if (t->art)
                write_text(&font, t->words, t->art, &t->art_w);
        }
    free(font.alpha);
    unsigned char *sheet = NULL;
    int w = 0, h = 0;
    if (!xnb_load_texture(CURSORS_XNB, &sheet, &w, &h, why, sizeof why))
        fprintf(stderr, "splash: no bar from Cursors.xnb (%s)\n", why);
    else if (!boot_progress_art(sheet, w, h))
        fprintf(stderr, "splash: no bar from Cursors.xnb (%dx%d)\n", w, h);
    free(sheet);
    fprintf(stderr, "splash: lettering and bar read in %.0f ms\n", armTicksToNs(armGetSystemTick() - t0) / 1e6);
}

static int decode(void)
{
    if (g_bg)
        return 1;
    uLongf n = SPLASH_BG_SIZE;
    unsigned char *bg = malloc(n);
    if (!bg || uncompress(bg, &n, splash_bg_z, sizeof splash_bg_z) != Z_OK) {
        free(bg);
        return 0;
    }
    for (int i = 0; i < 3; i++) {
        uLongf m = (uLongf)(g_texts[i].w * g_texts[i].h);
        g_texts[i].mask = malloc(m);
        if (g_texts[i].mask && uncompress(g_texts[i].mask, &m, g_texts[i].z, g_texts[i].zsize) != Z_OK) {
            free(g_texts[i].mask);
            g_texts[i].mask = NULL;
        }
    }
#ifdef SPLASH_TILED
    g_tile = malloc(SPLASH_TILE_W * SPLASH_TILE_H * 4);
    g_tile32 = malloc(SPLASH_TILE_W * SPLASH_TILE_H * sizeof(u32));
    g_grad = malloc((size_t)SPLASH_W * SPLASH_H * sizeof(u32));
    g_grad_k = malloc((size_t)SPLASH_W * SPLASH_H * sizeof(u32));
    g_field = malloc((size_t)FIELD_W * FIELD_H);
    if (!g_tile || !g_tile32 || !g_grad || !g_grad_k || !g_field || !load_water_tile()) {
        free(g_tile); free(g_tile32); free(g_grad); free(g_grad_k); free(g_field);
        g_tile = NULL; g_tile32 = NULL; g_grad = NULL; g_grad_k = NULL; g_field = NULL;
    } else {
        g_tile_alpha = g_tile[3];
        for (int i = 0; i < SPLASH_TILE_W * SPLASH_TILE_H; i++) {
            const unsigned char *c = g_tile + i * 4;
            g_tile32[i] = 0xFF000000u | (c[2] << 16) | (c[1] << 8) | c[0];
            if (c[3] != g_tile_alpha) g_tile_alpha = -1;
        }
        // from the top-left colour to the bottom-right one, along a line SPLASH_GRAD_DEG below horizontal
        double ca = cos(SPLASH_GRAD_DEG * M_PI / 180.0), sa = sin(SPLASH_GRAD_DEG * M_PI / 180.0);
        double span = SPLASH_W * ca + SPLASH_H * sa;
        unsigned keep = g_tile_alpha >= 0 ? 255u - (unsigned)g_tile_alpha : 255u;
        for (int y = 0; y < SPLASH_H; y++)
            for (int x = 0; x < SPLASH_W; x++) {
                double f = (x * ca + y * sa) / span;
                unsigned ch[3], chk[3];
                for (int k = 0; k < 3; k++) {
                    int a = (SPLASH_GRAD_FROM >> (16 - 8 * k)) & 0xFF, b = (SPLASH_GRAD_TO >> (16 - 8 * k)) & 0xFF;
                    ch[k] = (unsigned)lround(a + (b - a) * f);
                    chk[k] = ch[k] * keep / 255;
                }
                g_grad[(size_t)y * SPLASH_W + x] = (ch[2] << 16) | (ch[1] << 8) | ch[0];
                g_grad_k[(size_t)y * SPLASH_W + x] = (chk[2] << 16) | (chk[1] << 8) | chk[0];
            }
        memset(g_field, 128, (size_t)FIELD_W * FIELD_H);
        load_stuff();
    }
#endif
    load_lettering();
    g_bg = bg;
    return 1;
}

static void release(void)
{
    free(g_bg);
    g_bg = NULL;
#ifdef SPLASH_TILED
    free(g_tile); free(g_tile32); free(g_grad); free(g_grad_k); free(g_field);
    g_tile = NULL; g_tile32 = NULL; g_grad = NULL; g_grad_k = NULL; g_field = NULL;
#endif
    for (int i = 0; i < 3; i++) {
        free(g_texts[i].mask);
        g_texts[i].mask = NULL;
        free(g_texts[i].art);
        g_texts[i].art = NULL;
    }
}

static inline u32 rgba(unsigned r, unsigned g, unsigned b) { return 0xFF000000u | (b << 16) | (g << 8) | r; }

static inline void blend(u32 *p, unsigned r, unsigned g, unsigned b, unsigned a)
{
    u32 c = *p;
    unsigned cr = c & 0xFF, cg = (c >> 8) & 0xFF, cb = (c >> 16) & 0xFF;
    *p = rgba((r * a + cr * (255 - a)) / 255, (g * a + cg * (255 - a)) / 255, (b * a + cb * (255 - a)) / 255);
}

#ifdef SPLASH_TILED
// The water moves smoothly (whole screen pixels); only the wobble below is in tile pixels
// (SPLASH_TILE_PX splash pixels each). Each tile column sits one tile pixel higher than the one
// to its left, wrapping every SPLASH_TILE_H / SPLASH_TILE_PX columns, so the grid isn't obvious;
// that pattern repeats every STAGGER_W splash pixels across.
// (SPLASH_TILE_PX, STAGGER_COLS and STAGGER_W are defined with g_tile above)
static u64 tile_ms(void) { return armTicksToNs(armGetSystemTick() - g_anim_start) / 1000000; }
// Splash pixels the water has moved up since the start (not wrapped).
static u64 tile_up_px(u64 ms) { return ms * TILE_SPEED / 1000; }
static int tile_scroll(u64 ms) { return (int)(tile_up_px(ms) % SPLASH_TILE_H); }
static int tile_scroll_x(u64 ms) { return (int)((ms * TILE_SPEED_X / 1000) % STAGGER_W); }
// The scanline wobble: each row of tile pixels is pushed left or right by a slow wave, snapped to
// whole tile pixels. Neighbouring rows are a little out of step (a small fixed offset of their
// own), and each row's speed drifts slightly up and down over time. row: the row of water, in
// tile pixels from where it started. Returns 0..2*WOBBLE_MAX tile pixels' worth of splash pixels.
#define WOBBLE_MAX 2       // tile pixels either way
#define WOBBLE_ROWS 22     // tile-pixel rows per wave
#define WOBBLE_MS 6500     // one wave cycle, on average
static double row_noise(u64 row, unsigned salt)
{
    u64 h = (row + 1) * 0x9E3779B97F4A7C15ull ^ (u64)salt * 0xBF58476D1CE4E5B9ull;
    h ^= h >> 31; h *= 0x94D049BB133111EBull; h ^= h >> 29;
    return (double)(h >> 11) / (double)(1ull << 53); // 0..1
}
static int tile_wobble(u64 row, u64 ms)
{
    double cycles = (double)ms / WOBBLE_MS
                  + 0.06 * sin(2.0 * M_PI * ((double)ms / 9100.0 + row_noise(row, 2))) // speed drifts a little
                  + 0.12 * row_noise(row, 1);                                            // a bit out of step
    double a = 2.0 * M_PI * ((double)(row % WOBBLE_ROWS) / WOBBLE_ROWS + cycles);
    int px = (int)lround(WOBBLE_MAX * sin(a));
    return (px + WOBBLE_MAX) * SPLASH_TILE_PX;
}
#endif

// The three status dots: dot i at time t (ms) has this brightness and is raised this many
// pixels (of the 1280x720 splash). They bounce one after the other.
static void dot_state(int i, u64 t_ms, unsigned *level, int *raise)
{
    double phase = fmod(t_ms / 900.0 - i * 0.18 + 1.0, 1.0);
    double up = phase < 0.5 ? sin(phase * 2.0 * M_PI) : 0.0; // up and down in the first half
    *level = 110 + (unsigned)(145 * up);
    *raise = (int)(9 * up + 0.5);
}

// Where the status text and dots go for a text.
static void text_place(int text, int *tx, int *ty, int *dots_x, int *dots_y)
{
    const Text *t = &g_texts[text];
    const int dots_w = 3 * 14;
    if (t->art) {
        *tx = (SPLASH_W - t->art_w - 28) / 2;
        *ty = SPLASH_H - 102;
        *dots_x = *tx + t->art_w + 4;
        *dots_y = *ty + 20; // on the line the letters stand on
        return;
    }
    *tx = (SPLASH_W - t->w - dots_w) / 2;
    *ty = SPLASH_H - 55 - t->h / 2; // above the progress bar
    *dots_x = *tx + t->w + 6;
    *dots_y = *ty + t->h - 15;
}

// Draws rows [y0, SPLASH_H) of the splash into dst (stride in pixels). phase: the time in ms
// for the dots; -1: dots still; -2: no dots (the GL animation draws them).
static void compose(u32 *dst, u32 stride, int y0, int text, int phase)
{
#ifdef SPLASH_TILED
    if (g_tile) {
        u64 ms = tile_ms(), up = tile_up_px(ms);
        int scroll = tile_scroll(ms), scroll_x = tile_scroll_x(ms);
        for (int y = y0; y < SPLASH_H; y++) {
            u32 *d = dst + (size_t)y * stride;
            const u32 *g = g_grad + (size_t)y * SPLASH_W, *gk = g_grad_k + (size_t)y * SPLASH_W;
            const unsigned char *frow = g_field + (size_t)((y + up) % FIELD_H) * FIELD_W;
            // walk the tile row by row piece: each tile column sits one tile pixel higher than the last
            int wx = scroll_x + tile_wobble((y + up) / SPLASH_TILE_PX, ms), wy = y + scroll;
            int tx = wx % SPLASH_TILE_W, col = (wx / SPLASH_TILE_W) % STAGGER_COLS;
            const u32 *trow = g_tile32 + (size_t)((wy + col * SPLASH_TILE_PX) % SPLASH_TILE_H) * SPLASH_TILE_W;
            const unsigned char *arow = g_tile + (size_t)((wy + col * SPLASH_TILE_PX) % SPLASH_TILE_H) * SPLASH_TILE_W * 4;
            int fx = wx % FIELD_W;
            for (int x = 0; x < SPLASH_W; x++) {
                unsigned f = frow[fx];
                if (f == 128 && g_tile_alpha >= 0) {
                    d[x] = trow[tx] + gk[x]; // no carries: tile + background*(1-alpha) <= 255 a channel
                } else {
                    // background * f/128 (the scattered things), then under the tile
                    unsigned m = f * (255 - arow[tx * 4 + 3]), gv = g[x], tv = trow[tx];
                    unsigned c0 = (tv & 0xFF) + (gv & 0xFF) * m / (128 * 255);
                    unsigned c1 = (tv >> 8 & 0xFF) + (gv >> 8 & 0xFF) * m / (128 * 255);
                    unsigned c2 = (tv >> 16 & 0xFF) + (gv >> 16 & 0xFF) * m / (128 * 255);
                    d[x] = rgba(c0 > 255 ? 255 : c0, c1 > 255 ? 255 : c1, c2 > 255 ? 255 : c2);
                }
                if (++fx == FIELD_W) fx = 0;
                if (++tx == SPLASH_TILE_W) {
                    tx = 0;
                    if (++col == STAGGER_COLS) col = 0;
                    size_t row = (size_t)((wy + col * SPLASH_TILE_PX) % SPLASH_TILE_H) * SPLASH_TILE_W;
                    trow = g_tile32 + row;
                    arow = g_tile + row * 4;
                }
            }
#if SPLASH_ART_W > 0
            const unsigned char *s = g_bg + (size_t)y * SPLASH_W * 3;
            for (int x = SPLASH_ART_X0; x < SPLASH_ART_X0 + SPLASH_ART_W; x++)
                d[x] = rgba(s[x * 3], s[x * 3 + 1], s[x * 3 + 2]);
#endif
            if (y >= SPLASH_H - BAND_H) // darker under the text
                for (int x = 0; x < SPLASH_W; x++) {
                    u32 c = d[x];
                    d[x] = rgba((c & 0xFF) * 45 / 100, (c >> 8 & 0xFF) * 45 / 100, (c >> 16 & 0xFF) * 45 / 100);
                }
        }
    } else
#endif
    for (int y = y0; y < SPLASH_H; y++) {
        const unsigned char *s = g_bg + (size_t)y * SPLASH_W * 3;
        u32 *d = dst + (size_t)y * stride;
        for (int x = 0; x < SPLASH_W; x++, s += 3)
            d[x] = rgba(s[0], s[1], s[2]);
    }
    const Text *t = &g_texts[text];
    int tx, ty, dots_x, dots_y;
    text_place(text, &tx, &ty, &dots_x, &dots_y);
    if (t->art) {
        // with the game's shadow: below, and below to the left
        for (int pass = 0; pass < 3; pass++)
            for (int y = 0; y < FONT_H; y++)
                for (int x = 0; x < t->art_w; x++) {
                    unsigned a = t->art[(size_t)y * t->art_w + x];
                    if (!a)
                        continue;
                    u32 *p = &dst[(size_t)(ty + y + (pass < 2 ? FONT_PX : 0)) * stride + tx + x - (pass == 0 ? FONT_PX : 0)];
                    blend(p, pass < 2 ? 0 : 255, pass < 2 ? 0 : 255, pass < 2 ? 0 : 255, pass < 2 ? a / 2 : a);
                }
    } else if (t->mask) {
        for (int y = 0; y < t->h; y++)
            for (int x = 0; x < t->w; x++) {
                unsigned a = t->mask[y * t->w + x];
                if (a) blend(&dst[(size_t)(ty + y + 2) * stride + tx + x + 2], 0, 0, 0, a * 3 / 5);
            }
        for (int y = 0; y < t->h; y++)
            for (int x = 0; x < t->w; x++) {
                unsigned a = t->mask[y * t->w + x];
                if (a) blend(&dst[(size_t)(ty + y) * stride + tx + x], 255, 255, 255, a);
            }
    }
    for (int i = 0; i < 3 && phase != -2; i++) {
        unsigned level = 230;
        int raise = 0;
        if (phase >= 0)
            dot_state(i, (u64)phase, &level, &raise);
        int dx = dots_x + i * (g_texts[text].art ? 10 : 14), dy = dots_y - raise;
        int size = t->art ? 2 * FONT_PX : 6;
        for (int y = 0; y < size; y++)
            for (int x = 0; x < size; x++)
                dst[(size_t)(dy + y) * stride + dx + x] = rgba(level, level, level);
    }
    BootBox boxes[BOOT_BOXES];
    int n = phase >= 0 ? boot_progress_boxes(boxes, SPLASH_W, SPLASH_H) : 0; // not in a still picture
    for (int i = 0; i < n; i++)
        for (int y = boxes[i].y; y < boxes[i].y + boxes[i].h; y++)
            for (int x = boxes[i].x; x < boxes[i].x + boxes[i].w; x++)
                dst[(size_t)y * stride + x] = rgba(boxes[i].r, boxes[i].g, boxes[i].b);
}

// canvas rows [y0, SPLASH_H) -> the framebuffer, scaled (nearest)
static void present_rows(u32 *dst, u32 stride, int y0)
{
    for (u32 dy = 0; dy < g_fb_h; dy++) {
        u32 sy = dy * SPLASH_H / g_fb_h;
        if ((int)sy < y0)
            continue;
        const u32 *src = g_canvas + (size_t)sy * SPLASH_W;
        u32 *d = dst + (size_t)dy * stride;
        if (g_fb_w == SPLASH_W)
            memcpy(d, src, SPLASH_W * sizeof(u32));
        else
            for (u32 dx = 0; dx < g_fb_w; dx++)
                d[dx] = src[dx * SPLASH_W / g_fb_w];
    }
}

static void splash_thread(void *arg)
{
    (void)arg;
    compose(g_canvas, SPLASH_W, 0, 0, 0);
    u64 start = g_anim_start;
    for (int frame = 0; !g_stop; frame++) {
        u32 stride = 0;
        u32 *p = framebufferBegin(&g_fb, &stride);
        if (p) {
            // both buffers get the whole picture once, then only the status band changes
            int y0 = frame < 2 ? 0 : SPLASH_H - BAND_H;
#ifdef SPLASH_TILED
            if (g_tile)
                y0 = 0; // the tiles move everywhere
#endif
            compose(g_canvas, SPLASH_W, y0 < SPLASH_H - BAND_H ? y0 : SPLASH_H - BAND_H, 0, (int)(armTicksToNs(armGetSystemTick() - start) / 1000000));
            present_rows(p, stride / sizeof(u32), y0);
            framebufferEnd(&g_fb); // waits for the screen, about 60 a second at most
        }
        svcSleepThread(16000000ULL);
    }
}

void splash_start(int smapi)
{
    g_smapi = smapi;
    g_anim_start = armGetSystemTick();
    boot_progress_start(smapi);
    splash_sound_start();
    if (!decode()) {
        fprintf(stderr, "splash: picture didn't decode\n");
        return;
    }
    g_canvas = malloc((size_t)SPLASH_W * SPLASH_H * sizeof(u32));
    if (!g_canvas)
        return;
    // the window's own size (the screen's, normally), put back for SDL afterwards
    g_win_w = g_win_h = 0;
    nwindowGetDimensions(nwindowGetDefault(), &g_win_w, &g_win_h);
    g_fb_w = g_win_w >= 640 && g_win_w <= 3840 ? g_win_w : SPLASH_W;
    g_fb_h = g_win_h >= 360 && g_win_h <= 2160 ? g_win_h : SPLASH_H;
    Result rc = framebufferCreate(&g_fb, nwindowGetDefault(), g_fb_w, g_fb_h, PIXEL_FORMAT_RGBA_8888, 2);
    if (R_FAILED(rc)) {
        fprintf(stderr, "splash: framebufferCreate(%ux%u) failed: 0x%x\n", g_fb_w, g_fb_h, rc);
        free(g_canvas);
        g_canvas = NULL;
        return;
    }
    fprintf(stderr, "splash: showing at %ux%u (window %ux%u)\n", g_fb_w, g_fb_h, g_win_w, g_win_h);
    framebufferMakeLinear(&g_fb);
    const size_t stack_size = 64 * 1024;
    g_stack = memalign(4096, stack_size);
    g_stop = 0;
    if (!g_stack || R_FAILED(threadCreate(&g_thread, splash_thread, NULL, g_stack, stack_size, 0x2e, -2)) ||
        R_FAILED(threadStart(&g_thread))) {
        fprintf(stderr, "splash: no thread\n");
        framebufferClose(&g_fb);
        free(g_canvas);
        g_canvas = NULL;
        return;
    }
    g_running = 1;
}

void splash_stop(void)
{
    if (!g_running)
        return;
    g_stop = 1;
    threadWaitForExit(&g_thread);
    threadClose(&g_thread);
    free(g_stack);
    g_stack = NULL;
    framebufferClose(&g_fb);
    if (g_win_w && g_win_h)
        nwindowSetDimensions(nwindowGetDefault(), g_win_w, g_win_h);
    free(g_canvas);
    g_canvas = NULL;
    g_running = 0;
    fprintf(stderr, "splash: handed the screen to the game\n");
}

// ---- the GL frame ----

typedef unsigned int GLenum;
typedef unsigned int GLuint;
typedef int GLint;
typedef int GLsizei;
extern void *SDL_GL_GetProcAddress(const char *name);
extern void SDL_GL_SwapWindow(void *window);

// One frame of the splash with the current GL context; 0 if GL lacks something.
static int draw_gl(void *window, int screen_w, int screen_h, int text)
{
    struct {
        void (*GenTextures)(GLsizei, GLuint *);
        void (*BindTexture)(GLenum, GLuint);
        void (*TexImage2D)(GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void *);
        void (*TexParameteri)(GLenum, GLenum, GLint);
        void (*DeleteTextures)(GLsizei, const GLuint *);
        void (*GenFramebuffers)(GLsizei, GLuint *);
        void (*BindFramebuffer)(GLenum, GLuint);
        void (*FramebufferTexture2D)(GLenum, GLenum, GLenum, GLuint, GLint);
        void (*DeleteFramebuffers)(GLsizei, const GLuint *);
        void (*BlitFramebuffer)(GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLint, unsigned int, GLenum);
        void (*Finish)(void);
    } gl;
#define LOAD(name) (*(void **)&gl.name = SDL_GL_GetProcAddress("gl" #name))
    LOAD(GenTextures); LOAD(BindTexture); LOAD(TexImage2D); LOAD(TexParameteri); LOAD(DeleteTextures);
    LOAD(GenFramebuffers); LOAD(BindFramebuffer); LOAD(FramebufferTexture2D); LOAD(DeleteFramebuffers);
    LOAD(BlitFramebuffer); LOAD(Finish);
#undef LOAD
    void **fns = (void **)&gl;
    for (size_t i = 0; i < sizeof gl / sizeof(void *); i++)
        if (!fns[i]) {
            fprintf(stderr, "splash: GL function %zu missing; no GL splash\n", i);
            return 0;
        }

    u32 *pixels = malloc((size_t)SPLASH_W * SPLASH_H * 4);
    if (pixels) {
        compose(pixels, SPLASH_W, 0, text, -1);
        enum {
            TEXTURE_2D = 0x0DE1, RGBA = 0x1908, RGBA8 = 0x8058, UNSIGNED_BYTE = 0x1401,
            MIN_FILTER = 0x2801, MAG_FILTER = 0x2800, LINEAR = 0x2601,
            READ_FB = 0x8CA8, DRAW_FB = 0x8CA9, COLOR0 = 0x8CE0, COLOR_BIT = 0x4000,
        };
        GLuint tex = 0, fbo = 0;
        gl.GenTextures(1, &tex);
        gl.BindTexture(TEXTURE_2D, tex);
        gl.TexParameteri(TEXTURE_2D, MIN_FILTER, LINEAR);
        gl.TexParameteri(TEXTURE_2D, MAG_FILTER, LINEAR);
        gl.TexImage2D(TEXTURE_2D, 0, RGBA8, SPLASH_W, SPLASH_H, 0, RGBA, UNSIGNED_BYTE, pixels);
        gl.GenFramebuffers(1, &fbo);
        gl.BindFramebuffer(READ_FB, fbo);
        gl.FramebufferTexture2D(READ_FB, COLOR0, TEXTURE_2D, tex, 0);
        gl.BindFramebuffer(DRAW_FB, 0);
        // rows go top-down in memory, GL's go bottom-up: flip while scaling to the screen
        gl.BlitFramebuffer(0, 0, SPLASH_W, SPLASH_H, 0, screen_h, screen_w, 0, COLOR_BIT, LINEAR);
        SDL_GL_SwapWindow(window);
        gl.Finish();
        gl.BindFramebuffer(READ_FB, 0);
        gl.BindTexture(TEXTURE_2D, 0);
        gl.DeleteFramebuffers(1, &fbo);
        gl.DeleteTextures(1, &tex);
        free(pixels);
    }
    return 1;
}

extern void *SDL_GL_CreateContext(void *window);
extern int SDL_GL_MakeCurrent(void *window, void *context);
extern void SDL_GL_DeleteContext(void *context);

// ---- the animated GL splash ----
//
// From the moment MonoGame's window exists until the game runs smoothly, a thread of ours draws
// the splash with moving dots into the window, with a GL context of its own. MonoGame's context
// stays current on the main thread without a surface (EGL_KHR_surfaceless_context, or a tiny
// pbuffer), so texture uploads and everything else work, but the game's own frames go nowhere and
// its swaps are skipped (mg_SDL_GL_SwapWindow asks splash_swap_hook). Once the game has drawn
// HANDOVER_FRAMES frames in a row each under HANDOVER_MS apart (past mod loading and Content
// Patcher's long first frame at the title), the thread stops after its last frame and MonoGame's
// context gets the window back; the splash stays on screen until the game's next frame replaces
// it. static_splash.txt in the app folder keeps the old still GL frames instead.

#define HANDOVER_FRAMES 30
#define HANDOVER_MS 150
#define FULL_FRAMES 12 // the progress bar is filled after this many

typedef struct {
    void (*GenTextures)(GLsizei, GLuint *);
    void (*BindTexture)(GLenum, GLuint);
    void (*TexImage2D)(GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void *);
    void (*TexParameteri)(GLenum, GLenum, GLint);
    void (*DeleteTextures)(GLsizei, const GLuint *);
    void (*GenFramebuffers)(GLsizei, GLuint *);
    void (*BindFramebuffer)(GLenum, GLuint);
    void (*FramebufferTexture2D)(GLenum, GLenum, GLenum, GLuint, GLint);
    void (*DeleteFramebuffers)(GLsizei, const GLuint *);
    void (*BlitFramebuffer)(GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLint, unsigned int, GLenum);
    void (*Enable)(GLenum);
    void (*Disable)(GLenum);
    void (*Scissor)(GLint, GLint, GLsizei, GLsizei);
    void (*ClearColor)(float, float, float, float);
    void (*Clear)(unsigned int);
    void (*Viewport)(GLint, GLint, GLsizei, GLsizei);
    void (*TexSubImage2D)(GLenum, GLint, GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, const void *);
    void (*Finish)(void);
} AnimGl;

static struct {
    EGLDisplay display;
    EGLSurface window_surface;  // the game window's surface
    EGLConfig config;
    EGLSurface game_surface;    // what MonoGame's context uses meanwhile (none, or a pbuffer)
    EGLContext game_context;
    void *window;
    int screen_w, screen_h;
    volatile int text;          // 0 starting up, 1/2 loading
    volatile int want;          // 1: draw; 0: let go of the window
    volatile int holding;       // the thread has the window surface
    volatile int quit;
    int running;
    Mutex lock;
    CondVar changed;
    pthread_t thread;
    u64 last_swap;              // the game's swaps, for the handover
    int smooth;
    int game_frames_skipped;
    int frames;
} g_anim;

static void anim_wait_released(void)
{
    mutexLock(&g_anim.lock);
    for (int waited = 0; g_anim.holding; waited++) {
        condvarWaitTimeout(&g_anim.changed, &g_anim.lock, 500000000ULL);
        if (g_anim.holding && waited % 4 == 3)
            fprintf(stderr, "splash: still waiting for the animation to let go of the window (frame %d)\n", g_anim.frames);
    }
    mutexUnlock(&g_anim.lock);
}

static void anim_set_want(int want)
{
    mutexLock(&g_anim.lock);
    g_anim.want = want;
    condvarWakeAll(&g_anim.changed);
    mutexUnlock(&g_anim.lock);
}

static void *anim_thread(void *arg)
{
    (void)arg;
    fprintf(stderr, "splash: animation thread started on core %d\n", svcGetCurrentProcessorNumber());
    eglBindAPI(EGL_OPENGL_API);
    EGLContext context = eglCreateContext(g_anim.display, g_anim.config, EGL_NO_CONTEXT, NULL);
    fprintf(stderr, "splash: animation context %p\n", context);
    if (context == EGL_NO_CONTEXT) {
        fprintf(stderr, "splash: animation thread has no GL context (0x%x)\n", eglGetError());
        mutexLock(&g_anim.lock);
        g_anim.quit = 1;
        g_anim.holding = 0;
        condvarWakeAll(&g_anim.changed);
        mutexUnlock(&g_anim.lock);
        return NULL;
    }
    AnimGl gl;
#define LOAD(name) (*(void **)&gl.name = (void *)eglGetProcAddress("gl" #name))
    LOAD(GenTextures); LOAD(BindTexture); LOAD(TexImage2D); LOAD(TexParameteri); LOAD(DeleteTextures);
    LOAD(GenFramebuffers); LOAD(BindFramebuffer); LOAD(FramebufferTexture2D); LOAD(DeleteFramebuffers);
    LOAD(BlitFramebuffer); LOAD(Enable); LOAD(Disable); LOAD(Scissor); LOAD(ClearColor); LOAD(Clear);
    LOAD(Viewport); LOAD(TexSubImage2D); LOAD(Finish);
#undef LOAD
    enum {
        TEXTURE_2D = 0x0DE1, RGBA = 0x1908, RGBA8 = 0x8058, UNSIGNED_BYTE = 0x1401,
        MIN_FILTER = 0x2801, MAG_FILTER = 0x2800, LINEAR = 0x2601,
        READ_FB = 0x8CA8, DRAW_FB = 0x8CA9, COLOR0 = 0x8CE0, COLOR_BIT = 0x4000, SCISSOR = 0x0C11,
    };
    u32 *pixels = malloc((size_t)SPLASH_W * SPLASH_H * 4);
    GLuint tex = 0, fbo = 0;
    int shown_text = -1;
#ifdef SPLASH_TILED
    // tiled: the whole frame is made on the CPU (compose) and uploaded each frame
    const int tiled = g_tile != NULL && pixels != NULL;
#else
    const int tiled = 0;
#endif
    const float sx = (float)g_anim.screen_w / SPLASH_W, sy = (float)g_anim.screen_h / SPLASH_H;

    for (;;) {
        // wait until we may draw (or quit), then take the window surface
        mutexLock(&g_anim.lock);
        while (!g_anim.want && !g_anim.quit)
            condvarWait(&g_anim.changed, &g_anim.lock);
        if (g_anim.quit) {
            mutexUnlock(&g_anim.lock);
            break;
        }
        mutexUnlock(&g_anim.lock);
        if (!eglMakeCurrent(g_anim.display, g_anim.window_surface, g_anim.window_surface, context)) {
            fprintf(stderr, "splash: animation can't use the window (0x%x)\n", eglGetError());
            mutexLock(&g_anim.lock);
            g_anim.quit = 1;
            condvarWakeAll(&g_anim.changed);
            mutexUnlock(&g_anim.lock);
            break;
        }
        mutexLock(&g_anim.lock);
        g_anim.holding = 1;
        mutexUnlock(&g_anim.lock);
        fprintf(stderr, "splash: animation has the window (frame %d)\n", g_anim.frames);
        eglSwapInterval(g_anim.display, 1);
        if (!tex) {
            gl.GenTextures(1, &tex);
            gl.BindTexture(TEXTURE_2D, tex);
            gl.TexParameteri(TEXTURE_2D, MIN_FILTER, LINEAR);
            gl.TexParameteri(TEXTURE_2D, MAG_FILTER, LINEAR);
            gl.GenFramebuffers(1, &fbo);
        }

        while (g_anim.want && !g_anim.quit) {
            int text = g_anim.text;
            if (text != shown_text && pixels) {
                compose(pixels, SPLASH_W, 0, text, -2);
                gl.BindTexture(TEXTURE_2D, tex);
                gl.TexImage2D(TEXTURE_2D, 0, RGBA8, SPLASH_W, SPLASH_H, 0, RGBA, UNSIGNED_BYTE, pixels);
                gl.BindFramebuffer(READ_FB, fbo);
                gl.FramebufferTexture2D(READ_FB, COLOR0, TEXTURE_2D, tex, 0);
                shown_text = text;
            }
            u64 t = armTicksToNs(armGetSystemTick() - g_anim_start) / 1000000;
#ifdef SPLASH_TILED
            if (tiled) {
                enum { NEAREST = 0x2600 };
                compose(pixels, SPLASH_W, 0, text, (int)t);
                gl.BindTexture(TEXTURE_2D, tex);
                gl.TexParameteri(TEXTURE_2D, MIN_FILTER, NEAREST);
                gl.TexParameteri(TEXTURE_2D, MAG_FILTER, NEAREST);
                gl.TexSubImage2D(TEXTURE_2D, 0, 0, 0, SPLASH_W, SPLASH_H, RGBA, UNSIGNED_BYTE, pixels);
                gl.BindFramebuffer(READ_FB, fbo);
                gl.BindFramebuffer(DRAW_FB, 0);
                gl.Viewport(0, 0, g_anim.screen_w, g_anim.screen_h);
                gl.Disable(SCISSOR);
                // rows top-down in memory, GL's bottom-up: flipped while scaling
                gl.BlitFramebuffer(0, 0, SPLASH_W, SPLASH_H, 0, g_anim.screen_h, g_anim.screen_w, 0, COLOR_BIT, NEAREST);
                gl.BindFramebuffer(READ_FB, 0);
                if (!eglSwapBuffers(g_anim.display, g_anim.window_surface))
                    fprintf(stderr, "splash: animation swap failed (0x%x)\n", eglGetError());
                g_anim.frames++;
                if (g_anim.frames == 1 || g_anim.frames % 300 == 0)
                    fprintf(stderr, "splash: animation frame %d at %.1f s\n", g_anim.frames, t / 1000.0);
                continue;
            }
#endif
            (void)tiled;
            gl.BindFramebuffer(READ_FB, fbo);
            gl.BindFramebuffer(DRAW_FB, 0);
            gl.Viewport(0, 0, g_anim.screen_w, g_anim.screen_h);
            gl.Disable(SCISSOR);
            // the picture (rows top-down in memory, GL's bottom-up: flip while scaling)
            gl.BlitFramebuffer(0, 0, SPLASH_W, SPLASH_H, 0, g_anim.screen_h, g_anim.screen_w, 0, COLOR_BIT, LINEAR);
            // the dots: small scissored clears, no shaders needed
            int tx, ty, dots_x, dots_y;
            text_place(text, &tx, &ty, &dots_x, &dots_y);
            gl.Enable(SCISSOR);
            for (int i = 0; i < 3; i++) {
                unsigned level;
                int raise;
                dot_state(i, t, &level, &raise);
                int x = (int)((dots_x + i * (g_texts[text].art ? 10 : 14)) * sx), y = (int)((dots_y - raise) * sy);
                int size = g_texts[text].art ? 2 * FONT_PX : 6, w = (int)(size * sx + 0.5f), h = (int)(size * sy + 0.5f);
                gl.Scissor(x, g_anim.screen_h - y - h, w, h);
                gl.ClearColor(level / 255.0f, level / 255.0f, level / 255.0f, 1.0f);
                gl.Clear(COLOR_BIT);
            }
            BootBox boxes[BOOT_BOXES];
            int n = boot_progress_boxes(boxes, SPLASH_W, SPLASH_H);
            for (int i = 0; i < n; i++) {
                int x0 = (int)(boxes[i].x * sx + 0.5f), x1 = (int)((boxes[i].x + boxes[i].w) * sx + 0.5f);
                int y0 = (int)(boxes[i].y * sy + 0.5f), y1 = (int)((boxes[i].y + boxes[i].h) * sy + 0.5f);
                gl.Scissor(x0, g_anim.screen_h - y1, x1 - x0, y1 - y0);
                gl.ClearColor(boxes[i].r / 255.0f, boxes[i].g / 255.0f, boxes[i].b / 255.0f, 1.0f);
                gl.Clear(COLOR_BIT);
            }
            gl.Disable(SCISSOR);
            gl.BindFramebuffer(READ_FB, 0);
            if (!eglSwapBuffers(g_anim.display, g_anim.window_surface)) // paced by the screen
                fprintf(stderr, "splash: animation swap failed (0x%x)\n", eglGetError());
            g_anim.frames++;
            if (g_anim.frames == 1 || g_anim.frames % 300 == 0)
                fprintf(stderr, "splash: animation frame %d at %.1f s\n", g_anim.frames, t / 1000.0);
        }

        // let go of the window; the last frame stays on screen
        gl.Finish();
        eglMakeCurrent(g_anim.display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        mutexLock(&g_anim.lock);
        g_anim.holding = 0;
        condvarWakeAll(&g_anim.changed);
        mutexUnlock(&g_anim.lock);
        fprintf(stderr, "splash: animation let go of the window (frame %d)\n", g_anim.frames);
    }

    if (eglMakeCurrent(g_anim.display, EGL_NO_SURFACE, EGL_NO_SURFACE, context)) {
#ifdef SPLASH_TILED
#endif
        if (fbo) gl.DeleteFramebuffers(1, &fbo);
        if (tex) gl.DeleteTextures(1, &tex);
        eglMakeCurrent(g_anim.display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    }
    eglDestroyContext(g_anim.display, context);
    free(pixels);
    fprintf(stderr, "splash: animation thread done\n");
    return NULL;
}

void splash_window_gone(void *window);

// Start the animation in MonoGame's new window. A throwaway context finds the window's EGL
// surface and config; the main thread then lets go of the window.
static int anim_start(void *window, int screen_w, int screen_h)
{
    struct stat st;
    if (stat("sdmc:/switch/stardew/static_splash.txt", &st) == 0) {
        fprintf(stderr, "splash: static_splash.txt found; still frames only\n");
        return 0;
    }
    void *probe = SDL_GL_CreateContext(window);
    if (!probe) {
        fprintf(stderr, "splash: no GL context to find the window surface\n");
        return 0;
    }
    EGLDisplay display = eglGetCurrentDisplay();
    EGLSurface surface = eglGetCurrentSurface(EGL_DRAW);
    EGLint config_id = 0, count = 0;
    EGLConfig config = NULL;
    eglQuerySurface(display, surface, EGL_CONFIG_ID, &config_id);
    EGLint attribs[] = {EGL_CONFIG_ID, config_id, EGL_NONE};
    int ok = display != EGL_NO_DISPLAY && surface != EGL_NO_SURFACE && eglChooseConfig(display, attribs, &config, 1, &count) && count == 1;
    SDL_GL_MakeCurrent(window, NULL);
    SDL_GL_DeleteContext(probe);
    if (!ok) {
        fprintf(stderr, "splash: couldn't find the window's EGL surface/config\n");
        return 0;
    }

    splash_window_gone(NULL); // (an animation still running in an older window)
    memset(&g_anim, 0, sizeof g_anim);
    g_anim.display = display;
    g_anim.window_surface = surface;
    g_anim.config = config;
    g_anim.window = window;
    g_anim.screen_w = screen_w;
    g_anim.screen_h = screen_h;
    g_anim.want = 1;
    mutexInit(&g_anim.lock);
    condvarInit(&g_anim.changed);
    // a pthread (the GL driver expects one), with room for its shader compiler
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 1024 * 1024);
    int rc = pthread_create(&g_anim.thread, &attr, anim_thread, NULL);
    pthread_attr_destroy(&attr);
    if (rc != 0) {
        fprintf(stderr, "splash: no animation thread (%d)\n", rc);
        return 0;
    }
    g_anim.running = 1;
    fprintf(stderr, "splash: animating in the game's window from its own thread (main thread on core %d)\n", svcGetCurrentProcessorNumber());
    return 1;
}

static void anim_stop(void)
{
    if (!g_anim.running)
        return;
    mutexLock(&g_anim.lock);
    g_anim.quit = 1;
    condvarWakeAll(&g_anim.changed);
    mutexUnlock(&g_anim.lock);
    pthread_join(g_anim.thread, NULL);
    g_anim.running = 0;
}

// Before SDL destroys a window or shuts down (MonoGame makes its window twice while the game
// starts, and SDL's video restarts in between): the animation stops first, so it never draws into
// a surface that's gone; the next window starts it again.
void splash_window_gone(void *window)
{
    if (!g_anim.running || (window && window != g_anim.window))
        return;
    fprintf(stderr, "splash: the game's window is going away; stopping the animation (frame %d)\n", g_anim.frames);
    anim_set_want(0);
    anim_wait_released();
    anim_stop();
    if (g_anim.game_context) {
        if (g_anim.game_surface != EGL_NO_SURFACE)
            eglDestroySurface(g_anim.display, g_anim.game_surface);
        g_anim.game_context = NULL;
        g_anim.game_surface = EGL_NO_SURFACE;
    }
}

// Right after MonoGame's window is made: the animation if it can start, else one still frame
// from a short-lived context of our own, so the screen doesn't go black.
void splash_window_frame(void *window, int screen_w, int screen_h)
{
    if (!g_bg || !window)
        return;
    if (anim_start(window, screen_w, screen_h))
        return;
    void *context = SDL_GL_CreateContext(window);
    if (!context) {
        fprintf(stderr, "splash: no GL context for the window frame\n");
        return;
    }
    if (draw_gl(window, screen_w, screen_h, 0))
        fprintf(stderr, "splash: shown in the game's window\n");
    SDL_GL_MakeCurrent(window, NULL);
    SDL_GL_DeleteContext(context);
}

// Before MonoGame makes its context (SDL makes it current on the window): the animation lets go.
void splash_before_context(void)
{
    if (!g_anim.running)
        return;
    fprintf(stderr, "splash: the game is making its GL context; asking the animation to pause\n");
    anim_set_want(0);
    anim_wait_released();
    fprintf(stderr, "splash: animation paused\n");
}

static int has_extension(EGLDisplay display, const char *name)
{
    const char *list = eglQueryString(display, EGL_EXTENSIONS);
    size_t n = strlen(name);
    for (const char *p = list; p && (p = strstr(p, name)); p += n)
        if ((p == list || p[-1] == ' ') && (p[n] == ' ' || p[n] == 0))
            return 1;
    return 0;
}

// With MonoGame's context made: the animation carries on (the context goes surfaceless meanwhile);
// without the animation, one still frame that stays up until the game draws.
void splash_gl_frame(void *window, int screen_w, int screen_h)
{
    if (!g_bg)
        return;
    if (g_anim.running && !g_anim.quit) {
        g_anim.game_context = eglGetCurrentContext();
        fprintf(stderr, "splash: game context %p made\n", g_anim.game_context);
        g_anim.game_surface = EGL_NO_SURFACE;
        // a small pbuffer first (a complete default framebuffer, as the game expects), else none
        int ok = 0;
        EGLint attribs[] = {EGL_WIDTH, 16, EGL_HEIGHT, 16, EGL_NONE};
        g_anim.game_surface = eglCreatePbufferSurface(g_anim.display, g_anim.config, attribs);
        if (g_anim.game_surface != EGL_NO_SURFACE)
            ok = eglMakeCurrent(g_anim.display, g_anim.game_surface, g_anim.game_surface, g_anim.game_context);
        if (!ok && g_anim.game_surface != EGL_NO_SURFACE) {
            eglDestroySurface(g_anim.display, g_anim.game_surface);
            g_anim.game_surface = EGL_NO_SURFACE;
        }
        if (!ok && has_extension(g_anim.display, "EGL_KHR_surfaceless_context"))
            ok = eglMakeCurrent(g_anim.display, EGL_NO_SURFACE, EGL_NO_SURFACE, g_anim.game_context);
        if (ok) {
            g_anim.text = g_smapi ? 1 : 2;
            g_anim.last_swap = armGetSystemTick();
            anim_set_want(1);
            fprintf(stderr, "splash: game context made; animation carries on (%s)\n",
                    g_anim.game_surface == EGL_NO_SURFACE ? "context surfaceless meanwhile" : "context on a pbuffer meanwhile");
            return;
        }
        fprintf(stderr, "splash: the game's context can't let go of the window (0x%x); still frame instead\n", eglGetError());
        eglMakeCurrent(g_anim.display, g_anim.window_surface, g_anim.window_surface, g_anim.game_context);
        g_anim.game_context = NULL;
    }
    anim_stop(); // (if the thread gave up)
    if (draw_gl(window, screen_w, screen_h, g_smapi ? 1 : 2))
        fprintf(stderr, "splash: GL frame shown until the game draws\n");
    release();
}

// mg_SDL_GL_SwapWindow asks first: 1 means skip this swap (the splash still has the screen, or
// this is the frame of the handover, drawn while the game had no window).
int splash_swap_hook(void)
{
    if (!g_anim.running || !g_anim.game_context) {
        splash_sound_fade(); // the game's own frames are on screen
        return 0;
    }
    u64 now = armGetSystemTick();
    u64 ms = armTicksToNs(now - g_anim.last_swap) / 1000000;
    g_anim.last_swap = now;
    g_anim.smooth = ms < HANDOVER_MS ? g_anim.smooth + 1 : 0;
    g_anim.game_frames_skipped++;
    if (g_anim.smooth >= FULL_FRAMES)
        boot_progress_full();
    if (g_anim.smooth < HANDOVER_FRAMES && !g_anim.quit)
        return 1;

    // hand over: the thread finishes its frame and lets go, MonoGame's context takes the window
    anim_set_want(0);
    anim_wait_released();
    if (!eglMakeCurrent(g_anim.display, g_anim.window_surface, g_anim.window_surface, g_anim.game_context))
        fprintf(stderr, "splash: the game's context couldn't take the window back (0x%x)\n", eglGetError());
    if (g_anim.game_surface != EGL_NO_SURFACE)
        eglDestroySurface(g_anim.display, g_anim.game_surface);
    int frames = g_anim.frames, skipped = g_anim.game_frames_skipped;
    anim_stop();
    g_anim.game_context = NULL;
    release();
    splash_sound_fade();
    boot_progress_end();
    fprintf(stderr, "splash: handed the window to the game after %d animation frames (%.1f s since start; %d game frames held back)\n",
            frames, armTicksToNs(now - g_anim_start) / 1e9, skipped);
    return 1;
}

#else // other apps: no splash

void splash_start(int smapi) { (void)smapi; }
void splash_stop(void) {}
void splash_gl_frame(void *window, int screen_w, int screen_h) { (void)window; (void)screen_w; (void)screen_h; }
void splash_window_frame(void *window, int screen_w, int screen_h) { (void)window; (void)screen_w; (void)screen_h; }
void splash_before_context(void) {}
void splash_window_gone(void *window) { (void)window; }
int splash_swap_hook(void) { return 0; }

#endif
