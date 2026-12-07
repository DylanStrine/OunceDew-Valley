// SPDX-License-Identifier: MIT
//
// How far loading is, for the bar on the loading screen (splash.c).
//
// Loading goes through stages (below). SMAPI reports each one, and each mod as it loads, starts and
// launches. After that Content Patcher reads and prepares its packs, which is most of the wait and which
// nothing reports, so the host counts the JSON files it reads (stat_cache.c), by size.
//
// Stages take very different times, also from one set of mods to another. So each start's times are kept
// in cache/loading-times.txt and the next start uses them: a stage gets as much of the bar as it took of
// the time. The first start uses the times below. Between two reports the bar creeps on towards where the
// next one should be, so it doesn't look stuck. It never goes back.

#if defined(HOST_APP_STARDEW) || defined(BOOT_PROGRESS_TEST)

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include "boot_progress.h"

#ifdef BOOT_PROGRESS_TEST
#include <pthread.h>
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
#define LOCK() pthread_mutex_lock(&g_lock)
#define UNLOCK() pthread_mutex_unlock(&g_lock)
extern double test_seconds;
static double seconds(void) { return test_seconds; }
#define CACHE "."
#else
#include <switch.h>
static Mutex g_lock;
#define LOCK() mutexLock(&g_lock)
#define UNLOCK() mutexUnlock(&g_lock)
int64_t switch2host_uptime_ms(void);
static double seconds(void) { return switch2host_uptime_ms() / 1000.0; }
#define CACHE "/switch/stardew/cache"
#endif

// The stages: 0 the runtime and SMAPI start, 1 the game starts, 2 mods are loaded, 3 their Entry
// methods, 4 their GameLaunched handlers, 5 Content Patcher's packs and the title. Without SMAPI there's
// only stage 0.
enum { STAGES = 6, PACKS = 5 };

typedef struct {
    double start[STAGES]; // when each stage began, in seconds
    double last[STAGES];  // and when its last report came
    double end;
    double bytes;         // read in the PACKS stage, 0: not known
} Times;

static const Times k_smapi = {{0, 8.5, 16, 28.5, 48, 61}, {0, 8.5, 28, 47.5, 60.5, 61}, 110, 0};
static const Times k_vanilla = {{0}, {0}, 15, 0};

static Times g_before, g_now; // the last start (or the defaults), and this one
static int g_on, g_smapi, g_stage, g_finished;
static double g_done, g_next, g_total; // in this stage: what's done, done at the next report, and all of it (0: not known)
static double g_reported;              // when the last report came
static double g_shown, g_drawn;        // the bar, 0 to 1, and when it was last drawn

static const char *file_name(void) { return g_smapi ? CACHE "/loading-times.txt" : CACHE "/loading-times-vanilla.txt"; }

static int valid(const Times *t)
{
    int stages = g_smapi ? STAGES : 1;
    for (int i = 0; i < stages; i++) {
        double next = i + 1 < stages ? t->start[i + 1] : t->end;
        if (!(t->start[i] >= 0 && t->last[i] >= t->start[i] && next >= t->last[i]))
            return 0;
    }
    return t->end > 1 && t->end < 3600 && t->bytes >= 0;
}

void boot_progress_start(int smapi)
{
    LOCK();
    g_smapi = smapi;
    g_before = smapi ? k_smapi : k_vanilla;
    FILE *f = fopen(file_name(), "r");
    if (f) {
        Times t = {0};
        int ok = fscanf(f, "1 %lf %lf", &t.end, &t.bytes) == 2;
        for (int i = 0; i < STAGES && ok; i++)
            ok = fscanf(f, "%lf %lf", &t.start[i], &t.last[i]) == 2;
        fclose(f);
        if (ok && valid(&t))
            g_before = t;
    }
    memset(&g_now, 0, sizeof g_now);
    g_stage = g_finished = 0;
    g_done = g_next = g_total = g_shown = 0;
    g_reported = g_drawn = seconds();
    g_on = 1;
    UNLOCK();
}

// From SMAPI: this many of the total are done in a stage (0 of 0 if there's nothing to count).
void switch2host_boot_progress(int stage, int done, int total)
{
    LOCK();
    if (g_on && !g_finished && stage >= g_stage && stage < STAGES) {
        double t = seconds();
        for (; g_stage < stage; g_stage++)
            g_now.start[g_stage + 1] = g_now.last[g_stage + 1] = t;
        g_now.last[stage] = t;
        g_reported = t;
        g_done = done;
        g_next = done < total ? done + 1 : total;
        g_total = stage == PACKS ? g_before.bytes : total;
    }
    UNLOCK();
}

int boot_progress_wants_files(void)
{
    return __atomic_load_n(&g_stage, __ATOMIC_RELAXED) == PACKS && !__atomic_load_n(&g_finished, __ATOMIC_RELAXED);
}

// A JSON file of this size is about to be read. The ones before it are done.
void boot_progress_file(int64_t bytes)
{
    LOCK();
    if (g_on && !g_finished && g_stage == PACKS && bytes > 0) {
        g_now.last[PACKS] = seconds();
        if (g_total > 0) // else the bar only goes by time
            g_reported = g_now.last[PACKS];
        g_done = g_now.bytes;
        g_now.bytes += (double)bytes;
        g_next = g_now.bytes;
    }
    UNLOCK();
}

// Where the bar should be, 0 to 1. With the lock.
static double estimate(double t)
{
    const Times *b = &g_before;
    if (g_finished)
        return 1;
    double from = b->start[g_stage], to = g_smapi && g_stage + 1 < STAGES ? b->start[g_stage + 1] : b->end;
    if (g_total > 0) {
        double start = from, span = b->last[g_stage] - start;
        if (g_done < g_total) {
            from = start + span * g_done / g_total;
            if (g_next < g_total) // else this is the last one: on to the next stage
                to = start + span * g_next / g_total;
        } else {
            from = b->last[g_stage];
        }
    }
    double wait = to - from, since = t - g_reported;
    if (wait > 0.01)
        from += wait * 0.95 * (1 - exp(-since / wait));
    double part = from / b->end;
    return part < 0.99 ? part : 0.99;
}

// The bar's position for a frame that's drawn now.
static double shown(void)
{
    LOCK();
    double t = seconds(), goal = estimate(t);
    if (goal > g_shown)
        g_shown += (goal - g_shown) * (1 - exp(-(t - g_drawn) / 0.15));
    if (g_finished && g_shown > 0.995)
        g_shown = 1;
    g_drawn = t;
    double now = g_shown;
    UNLOCK();
    return now;
}

// ---- The bar's look ----
//
// It's the game's energy bar on its side, from your copy of the game: the game draws that as a top with
// an E on it, a middle that's stretched and a bottom, at (256, 408), (256, 424) and (256, 448) in its
// Cursors picture, 12x16 pixels each. Here the bottom is on the left and the E is left off.
// Without the game's picture it's a plain white bar.

enum { ART_LONG = 120, ART_HIGH = 12, ART_PX = 4 }; // in the art's pixels, and how big those are

static BootBox g_art[BOOT_BOXES - 2]; // the empty bar, at 0, 0
static int g_art_count;

// The pixel of the game's picture at x, y in the empty bar; NULL: nothing there.
static const unsigned char *art_pixel(const unsigned char *cursors, int width, int x, int y)
{
    enum { FRAME_END = 10 }; // the bar proper ends this far into the top; above that is the E
    int from_end = ART_LONG - 1 - x, sy;
    // The last two columns close the bar where the E was: the left end's outline, the other way round.
    if (from_end == 0 && (y < 2 || y > 9))
        return NULL;
    if (from_end == 1 && (y == 0 || y == 11))
        return NULL;
    if (from_end == 0 || (from_end == 1 && (y == 1 || y == 10)))
        return cursors + ((size_t)(448 + 15) * width + 256 + 5) * 4;
    int row = from_end + FRAME_END; // down the game's upright bar
    if (row < 16)
        sy = 408 + row;
    else if (x < 16)
        sy = 448 + 15 - x;
    else
        sy = 424 + (row - 16) * 16 / (ART_LONG + FRAME_END - 32);
    const unsigned char *c = cursors + ((size_t)sy * width + 256 + y) * 4;
    return c[3] ? c : NULL;
}

int boot_progress_art(const unsigned char *cursors, int width, int height)
{
    g_art_count = 0;
    if (width < 268 || height < 464)
        return 0;
    static unsigned char done[ART_HIGH][ART_LONG];
    memset(done, 0, sizeof done);
    int n = 0;
    for (int y = 0; y < ART_HIGH; y++)
        for (int x = 0; x < ART_LONG; x++) {
            const unsigned char *c = art_pixel(cursors, width, x, y);
            if (done[y][x] || !c)
                continue;
            // the biggest box of this colour from here: right, then down
            #define SAME(px, py) ({ const unsigned char *o = art_pixel(cursors, width, px, py); o && !done[py][px] && !memcmp(o, c, 3); })
            int w = 1, h = 1;
            while (x + w < ART_LONG && SAME(x + w, y))
                w++;
            for (; y + h < ART_HIGH; h++) {
                int k = 0;
                while (k < w && SAME(x + k, y + h))
                    k++;
                if (k < w)
                    break;
            }
            #undef SAME
            for (int k = 0; k < h; k++)
                memset(&done[y + k][x], 1, (size_t)w);
            if (n == BOOT_BOXES - 2)
                return 0;
            g_art[n++] = (BootBox){x * ART_PX, y * ART_PX, w * ART_PX, h * ART_PX, c[0], c[1], c[2]};
        }
    g_art_count = n;
    return 1;
}

// The bar as filled boxes, first to last, in pixels of a picture of this size.
int boot_progress_boxes(BootBox *out, int width, int height)
{
    if (!g_on)
        return 0;
    int n = 0;
    if (g_art_count) {
        const int x = (width - ART_LONG * ART_PX) / 2, y = height - 10 - ART_HIGH * ART_PX;
        for (; n < g_art_count; n++) {
            out[n] = g_art[n];
            out[n].x += x;
            out[n].y += y;
        }
        // the fill, in whole pixels of the art: green, darker at its end, like the energy
        int full = (int)lround((ART_LONG - 5) * shown());
        if (full > 1)
            out[n++] = (BootBox){x + 2 * ART_PX, y + 3 * ART_PX, (full - 1) * ART_PX, 6 * ART_PX, 55, 255, 0};
        if (full > 0)
            out[n++] = (BootBox){x + (1 + full) * ART_PX, y + 3 * ART_PX, ART_PX, 6 * ART_PX, 5, 205, 0};
        return n;
    }
    enum { W = 480, H = 14, EDGE = 2, GAP = 2 };
    const int x = (width - W) / 2, y = height - 22;
    const int inside = W - 2 * (EDGE + GAP);
    int full = (int)lround(inside * shown());
    out[n++] = (BootBox){x + EDGE, y, W - 2 * EDGE, H, 235, 235, 235};                          // the edge, without its corners
    out[n++] = (BootBox){x, y + EDGE, W, H - 2 * EDGE, 235, 235, 235};
    out[n++] = (BootBox){x + EDGE, y + EDGE, W - 2 * EDGE, H - 2 * EDGE, 16, 28, 54};           // the inside
    if (full > 0)
        out[n++] = (BootBox){x + EDGE + GAP, y + EDGE + GAP, full, H - 2 * (EDGE + GAP), 255, 255, 255};
    return n;
}

// The game runs: fill the bar.
void boot_progress_full(void)
{
    LOCK();
    if (g_on && !g_finished) {
        g_now.end = seconds();
        __atomic_store_n(&g_finished, 1, __ATOMIC_RELAXED);
    }
    UNLOCK();
}

// The loading screen is gone: keep the times for the next start.
void boot_progress_end(void)
{
    LOCK();
    int on = g_on, complete = g_finished && (!g_smapi || g_stage == PACKS);
    g_on = 0;
    Times t = g_now;
    UNLOCK();
    if (!on)
        return;
    if (complete && valid(&t)) {
        mkdir(CACHE, 0777);
        FILE *f = fopen(file_name(), "w");
        if (f) {
            fprintf(f, "1 %.2f %.0f\n", t.end, t.bytes);
            for (int i = 0; i < STAGES; i++)
                fprintf(f, "%.2f %.2f\n", t.start[i], t.last[i]);
            fclose(f);
        }
    }
    fprintf(stderr, "splash: loading took %.1f s (stages from %.1f, %.1f, %.1f, %.1f, %.1f s; the last file at %.1f s, %.1f MiB)%s\n",
            t.end, t.start[1], t.start[2], t.start[3], t.start[4], t.start[5], t.last[5], t.bytes / 1048576, complete ? "" : "; not kept");
}

#endif
