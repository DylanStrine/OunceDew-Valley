// SPDX-License-Identifier: MIT
//
// The beach's waves on the loading screen: the game's own "ocean" sound, read from your copy of
// the game (Content/XACT; nothing is bundled) and looped quietly until the game has the screen,
// then faded out. Two outputs, never open at the same time:
//  1. Until the game opens its sound: audout, from a thread here (reading included, so the boot
//     doesn't wait for it). It fades out when the game makes its GL context, and is closed and
//     its thread joined before the game's output opens.
//  2. From then on: mixed into the game's own output (OpenAL Soft -> SDL -> audren). The linker
//     sends OpenAL's SDL_OpenAudioDevice call here (--wrap, host/Makefile), and our callback adds
//     the waves to what OpenAL wrote.
// If anything is missing or fails, there's just no beach sound. no_splash_sound.txt turns it off.
// The wrapper also logs the game's own sound: the output it got, and when it was first audible.

#ifdef HOST_APP_STARDEW

#include "splash_sound.h"
#include "xact.h"
#include <SDL2/SDL_audio.h>
#include <SDL2/SDL_error.h>
#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <switch.h>

#define SOUND_DIR "sdmc:/switch/stardew/Content/XACT"
#define SOUND_CUE "ocean"
#define SOUND_GAIN 0.35f
#define FADE_IN_S 1.5f
#define FADE_OUT_S 2.0f
#define YIELD_S 0.1f // audout, when the game is about to open its sound
#define BUFFERS 4
#define BUFFER_BYTES 0x4000 // 4096 frames, 85 ms
#define BUFFER_FRAMES (BUFFER_BYTES / 4)
#define MAX_BLOCK_FRAMES 1024

static Thread g_thread;
static int g_started;
static volatile int g_fade, g_yield, g_quit;

typedef struct {
    XactWave wave;
    int block, frame;     // where we are: the block decoded below, and the next frame in it
    double position;      // between a and b, for the sample rate
    int16_t a[2], b[2];
    float gain;
    u64 busy_ticks;
    int16_t pcm[2 * MAX_BLOCK_FRAMES];
} Player;

static Player *g_player; // the loaded wave; set by the thread, used by the mixer once it has ended

static void next_frame(Player *p)
{
    if (p->frame >= p->wave.block_frames) {
        p->block = (p->block + 1) % p->wave.blocks;
        p->frame = 0;
        xact_decode_block(&p->wave, p->block, p->pcm);
    }
    memcpy(p->a, p->b, sizeof p->a);
    memcpy(p->b, p->pcm + 2 * p->frame++, sizeof p->b);
}

static void start_wave(Player *p)
{
    p->block = p->frame = 0;
    p->position = 0;
    p->gain = 0;
    xact_decode_block(&p->wave, 0, p->pcm);
    next_frame(p);
    next_frame(p);
}

// The next output frame, in 16-bit units; fade_s is the fade-out's length, 0 when not fading.
static void next_output(Player *p, float *out, double step, float output_rate, float fade_s)
{
    p->gain += fade_s > 0 ? -SOUND_GAIN / (fade_s * output_rate) : SOUND_GAIN / (FADE_IN_S * output_rate);
    p->gain = p->gain < 0 ? 0 : p->gain > SOUND_GAIN ? SOUND_GAIN : p->gain;
    for (int c = 0; c < 2; c++)
        out[c] = (p->a[c] + (p->b[c] - p->a[c]) * (float)p->position) * p->gain;
    for (p->position += step; p->position >= 1; p->position -= 1)
        next_frame(p);
}

// Fills one audout buffer; returns 0 once faded out.
static int fill(Player *p, int16_t *out, double step, float output_rate)
{
    float fade_s = g_yield ? YIELD_S : g_fade ? FADE_OUT_S : 0;
    for (int i = 0; i < BUFFER_FRAMES; i++) {
        float v[2];
        next_output(p, v, step, output_rate, fade_s);
        out[2 * i] = (int16_t)v[0];
        out[2 * i + 1] = (int16_t)v[1];
    }
    return !(fade_s > 0 && p->gain <= 0);
}

static void sound_thread(void *arg)
{
    (void)arg;
    char why[96] = "";
    u64 begin = armGetSystemTick();
    Player *p = calloc(1, sizeof *p);
    unsigned char *memory = memalign(0x1000, BUFFERS * BUFFER_BYTES);
    if (!p || !memory || !xact_load_wave(SOUND_DIR, SOUND_CUE, &p->wave, why, sizeof why) || p->wave.block_frames > MAX_BLOCK_FRAMES) {
        fprintf(stderr, "splash: no beach sound (%s)\n", why[0] ? why : "out of memory or an unexpected format");
        goto done;
    }
    g_player = p; // kept from here on: the mixer uses it after this thread
    u64 loaded = armGetSystemTick();
    if (g_yield)
        goto done;
    Result rc = audoutInitialize();
    if (R_FAILED(rc)) {
        fprintf(stderr, "splash: no beach sound (audoutInitialize: 0x%x)\n", rc);
        goto done;
    }
    if (audoutGetChannelCount() != 2 || audoutGetPcmFormat() != PcmFormat_Int16 || !audoutGetSampleRate() ||
        R_FAILED(rc = audoutStartAudioOut())) {
        fprintf(stderr, "splash: no beach sound (audio output: %u channels, %u Hz, 0x%x)\n", audoutGetChannelCount(), audoutGetSampleRate(), rc);
        audoutExit();
        goto done;
    }
    fprintf(stderr, "splash: playing the beach's waves (%d KiB read in %d ms, output open in %d ms)\n", (int)(p->wave.size / 1024),
            (int)(armTicksToNs(loaded - begin) / 1000000), (int)(armTicksToNs(armGetSystemTick() - loaded) / 1000000));

    float rate = (float)audoutGetSampleRate();
    double step = p->wave.rate / (double)rate;
    start_wave(p);

    AudioOutBuffer buffers[BUFFERS];
    memset(buffers, 0, sizeof buffers);
    int more = 1, queued = 0, played = 0;
    for (int i = 0; i < BUFFERS; i++) {
        buffers[i].buffer = memory + i * BUFFER_BYTES;
        buffers[i].buffer_size = buffers[i].data_size = BUFFER_BYTES;
        fill(p, buffers[i].buffer, step, rate);
        armDCacheFlush(buffers[i].buffer, BUFFER_BYTES);
        if (R_SUCCEEDED(audoutAppendAudioOutBuffer(&buffers[i])))
            queued++;
    }
    while (queued > 0 && !g_quit) {
        AudioOutBuffer *released = NULL;
        u32 count = 0;
        rc = audoutWaitPlayFinish(&released, &count, 250000000ULL);
        if (R_FAILED(rc) && R_VALUE(rc) != KERNELRESULT(TimedOut))
            break;
        // (each call gives back one buffer; take any others that finished too)
        while (R_SUCCEEDED(rc) && count && released) {
            queued--;
            played++;
            if (more) {
                u64 t = armGetSystemTick();
                more = fill(p, released->buffer, step, rate);
                armDCacheFlush(released->buffer, BUFFER_BYTES);
                p->busy_ticks += armGetSystemTick() - t;
                if (R_SUCCEEDED(audoutAppendAudioOutBuffer(released)))
                    queued++;
            }
            released = NULL;
            count = 0;
            rc = audoutGetReleasedAudioOutBuffer(&released, &count);
        }
    }
    audoutStopAudioOut();
    audoutExit();
    fprintf(stderr, "splash: beach sound's own output closed after %.1f s (%.1f ms of CPU time)\n", played * BUFFER_FRAMES / rate,
            armTicksToNs(p->busy_ticks) / 1e6);
done:
    if (p && p != g_player) {
        free(p->wave.data);
        free(p);
    }
    free(memory);
}

void splash_sound_start(void)
{
    struct stat st;
    if (g_started || stat("sdmc:/switch/stardew/no_splash_sound.txt", &st) == 0)
        return;
    g_fade = g_yield = g_quit = 0;
    // Just above the runtime's threads (0x2c), so a busy boot doesn't make it crackle.
    Result rc = threadCreate(&g_thread, sound_thread, NULL, NULL, 64 * 1024, 0x2b, -2);
    if (R_FAILED(rc))
        return;
    if (R_FAILED(threadStart(&g_thread))) {
        threadClose(&g_thread);
        return;
    }
    g_started = 1;
}

void splash_sound_fade(void) { g_fade = 1; }

void splash_sound_yield(void) { g_yield = 1; }

void splash_sound_stop(void)
{
    if (!g_started)
        return;
    g_quit = 1;
    threadWaitForExit(&g_thread);
    threadClose(&g_thread);
    g_started = 0;
}

// The game's own output. SDL's Switch driver has one device, so one set of state is enough.

static struct {
    SDL_AudioCallback callback; // OpenAL's
    void *userdata;
    SDL_AudioFormat format;
    int channels, rate;
    int mixing;
    u64 opened, audible_frames;
    int logged;
} g_game;

static float clamp(float v, float limit) { return v < -limit ? -limit : v > limit ? limit : v; }

static void SDLCALL game_callback(void *userdata, Uint8 *stream, int len)
{
    (void)userdata;
    g_game.callback(g_game.userdata, stream, len);
    int is_float = g_game.format == AUDIO_F32SYS;
    if (!is_float && g_game.format != AUDIO_S16SYS)
        return;
    int channels = g_game.channels;
    int frames = len / (channels * (is_float ? 4 : 2));
    float *f = (float *)stream;
    int16_t *s = (int16_t *)stream;

    // For native.log: is the game itself making any sound? (before the waves are added)
    if (g_game.logged < 2) {
        int audible = 0;
        for (int i = 0; i < frames * channels && !audible; i++)
            audible = is_float ? f[i] > 0.002f || f[i] < -0.002f : s[i] > 64 || s[i] < -64;
        if (audible)
            g_game.audible_frames += frames;
        double since = armTicksToNs(armGetSystemTick() - g_game.opened) / 1e9;
        if (g_game.logged == 0 && audible) {
            g_game.logged = 1;
            fprintf(stderr, "mg: the game's first audible sound, %.1f s after its output opened\n", since);
        } else if (g_game.logged == 1 && g_game.audible_frames > 5 * (u64)g_game.rate) {
            g_game.logged = 2;
            fprintf(stderr, "mg: the game has made 5 s of sound, %.1f s after its output opened\n", since);
        }
    }

    if (!g_game.mixing)
        return;
    Player *p = g_player;
    float fade_s = g_fade ? FADE_OUT_S : 0;
    double step = p->wave.rate / (double)g_game.rate;
    for (int i = 0; i < frames; i++) {
        float v[2];
        next_output(p, v, step, (float)g_game.rate, fade_s);
        for (int c = 0; c < 2; c++) { // front left and right come first in every layout
            int at = i * channels + c;
            if (is_float)
                f[at] = clamp(f[at] + v[c] / 32768.0f, 1.0f);
            else
                s[at] = (int16_t)clamp(s[at] + v[c], 32767.0f);
        }
    }
    if (g_fade && p->gain <= 0) {
        g_game.mixing = 0;
        fprintf(stderr, "splash: beach sound faded out\n");
    }
}

SDL_AudioDeviceID __real_SDL_OpenAudioDevice(const char *, int, const SDL_AudioSpec *, SDL_AudioSpec *, int);

SDL_AudioDeviceID __wrap_SDL_OpenAudioDevice(const char *device, int iscapture, const SDL_AudioSpec *desired, SDL_AudioSpec *obtained, int allowed)
{
    if (iscapture || !desired || !desired->callback)
        return __real_SDL_OpenAudioDevice(device, iscapture, desired, obtained, allowed);

    u64 begin = armGetSystemTick();
    g_yield = 1;
    if (g_started) { // audout closes before the game's output opens
        threadWaitForExit(&g_thread);
        threadClose(&g_thread);
        g_started = 0;
    }
    u64 waited = armGetSystemTick();

    SDL_AudioSpec want = *desired, got;
    memset(&got, 0, sizeof got);
    want.callback = game_callback;
    want.userdata = NULL;
    // The device starts paused, so nothing reads g_game before it's filled in below; the callback
    // is set first all the same.
    g_game.callback = desired->callback;
    g_game.userdata = desired->userdata;
    g_game.mixing = 0;
    SDL_AudioDeviceID id = __real_SDL_OpenAudioDevice(device, iscapture, &want, &got, allowed);
    if (!id) {
        fprintf(stderr, "mg: the game's sound output didn't open: %s\n", SDL_GetError());
        return id;
    }
    g_game.format = got.format;
    g_game.channels = got.channels;
    g_game.rate = got.freq;
    g_game.opened = armGetSystemTick();
    if (g_player && !g_fade && got.channels >= 2 && got.freq > 0) {
        start_wave(g_player);
        g_game.mixing = 1;
    }
    fprintf(stderr, "mg: the game's sound output is open: %d Hz, %d channels, format 0x%x, %d frames a buffer (waited %d ms for the beach sound%s)\n",
            got.freq, got.channels, got.format, got.samples, (int)(armTicksToNs(waited - begin) / 1000000),
            g_game.mixing ? ", which carries on in it" : "");
    if (obtained) {
        *obtained = got;
        obtained->callback = desired->callback;
        obtained->userdata = desired->userdata;
    }
    return id;
}

#endif
