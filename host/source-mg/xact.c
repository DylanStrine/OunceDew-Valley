// SPDX-License-Identifier: MIT
//
// Reads one sound from your copy of the game's XACT banks (Content/XACT), for the loading screen.
// Sound Bank.xsb maps cue names to sounds, and sounds to a track number in a wave bank; the .xwb
// has a table of tracks and their data. Only what a plain looping cue needs is handled.

#include "xact.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned rd16(const unsigned char *p) { return p[0] | p[1] << 8; }
static uint32_t rd32(const unsigned char *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

static int fail(char *why, size_t n, const char *text)
{
    snprintf(why, n, "%s", text);
    return 0;
}

// The wave bank's name and the track number of a cue.
static int find_track(const unsigned char *s, size_t size, const char *cue, char bank[65], unsigned *track)
{
#define NEED(at, n) do { if ((size_t)(at) > size || size - (size_t)(at) < (size_t)(n)) return 0; } while (0)
    NEED(0, 138);
    if (memcmp(s, "SDBK", 4) != 0 || rd16(s + 6) != 43)
        return 0;
    unsigned simple = rd16(s + 19), complex_cues = rd16(s + 21), banks = s[27], names_len = rd16(s + 30);
    uint32_t simple_at = rd32(s + 34), complex_at = rd32(s + 38), names_at = rd32(s + 42), bank_names_at = rd32(s + 58);
    NEED(names_at, names_len);
    unsigned index = 0, total = simple + complex_cues;
    size_t at = names_at, end = (size_t)names_at + names_len;
    for (; index < total && at < end; index++) {
        const unsigned char *zero = memchr(s + at, 0, end - at);
        if (!zero)
            return 0;
        if (strcmp((const char *)s + at, cue) == 0)
            break;
        at = (size_t)(zero - s) + 1;
    }
    if (index >= total || at >= end)
        return 0;

    uint32_t sound;
    if (index < simple) {
        size_t c = (size_t)simple_at + 5u * index;
        NEED(c, 5);
        sound = rd32(s + c + 1);
    } else {
        size_t c = (size_t)complex_at + 15u * (index - simple);
        NEED(c, 15);
        if (!(s[c] & 4))
            return 0; // random variations
        sound = rd32(s + c + 1);
    }
    NEED(sound, 12);
    unsigned flags = s[sound], bank_index;
    size_t p = (size_t)sound + 9;
    if (!(flags & 1)) {
        *track = rd16(s + p);
        bank_index = s[p + 2];
    } else {
        unsigned clips = s[p++];
        if (!clips)
            return 0;
        if (flags & 0x0e) { NEED(p, 2); p += rd16(s + p); } // RPC curves
        if (flags & 0x10) { NEED(p, 2); p += rd16(s + p); } // DSP presets
        NEED(p, 9);
        uint32_t clip = rd32(s + p + 1);
        NEED(clip, 12);
        if (!s[clip] || (rd32(s + clip + 1) & 0x1f) != 1)
            return 0; // not a plain "play wave"
        *track = rd16(s + clip + 9);
        bank_index = s[clip + 11];
    }
    if (bank_index >= banks)
        return 0;
    NEED((size_t)bank_names_at + 64u * bank_index, 64);
    memcpy(bank, s + bank_names_at + 64u * bank_index, 64);
    bank[64] = 0;
    return 1;
#undef NEED
}

int xact_load_wave(const char *dir, const char *cue, XactWave *wave, char *why, size_t why_len)
{
    memset(wave, 0, sizeof *wave);
    char path[512], bank[65];
    snprintf(path, sizeof path, "%s/Sound Bank.xsb", dir);
    FILE *f = fopen(path, "rb");
    if (!f)
        return fail(why, why_len, "no Sound Bank.xsb");
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    unsigned char *xsb = size > 0 && size < 4 * 1024 * 1024 ? malloc((size_t)size) : NULL;
    int ok = xsb && fread(xsb, 1, (size_t)size, f) == (size_t)size;
    fclose(f);
    unsigned track = 0;
    ok = ok && find_track(xsb, (size_t)size, cue, bank, &track);
    free(xsb);
    if (!ok)
        return fail(why, why_len, "cue not found in Sound Bank.xsb");

    snprintf(path, sizeof path, "%s/%s.xwb", dir, bank);
    f = fopen(path, "rb");
    if (!f)
        return fail(why, why_len, "no wave bank");
    const char *error = "unexpected wave bank format";
    unsigned char h[52], info[96], e[24];
    if (fread(h, 1, sizeof h, f) != sizeof h || memcmp(h, "WBND", 4) != 0)
        goto bad;
    uint32_t info_at = rd32(h + 12), table_at = rd32(h + 20), data_at = rd32(h + 44), data_len = rd32(h + 48);
    if (fseek(f, (long)info_at, SEEK_SET) != 0 || fread(info, 1, sizeof info, f) != sizeof info)
        goto bad;
    if (track >= rd32(info + 4) || rd32(info + 72) != sizeof e)
        goto bad;
    if (fseek(f, (long)(table_at + sizeof e * track), SEEK_SET) != 0 || fread(e, 1, sizeof e, f) != sizeof e)
        goto bad;
    uint32_t format = rd32(e + 4), at = rd32(e + 8), len = rd32(e + 12);
    wave->channels = format >> 2 & 7;
    wave->rate = format >> 5 & 0x3ffff;
    int per_channel = (int)(format >> 23 & 0xff) + 22;
    if ((format & 3) != 2 || wave->channels < 1 || wave->channels > 2 || wave->rate < 8000 || wave->rate > 96000) {
        error = "the sound isn't MS-ADPCM";
        goto bad;
    }
    wave->block_align = per_channel * wave->channels;
    wave->block_frames = (per_channel - 7) * 2 + 2;
    wave->blocks = (int)(len / (unsigned)wave->block_align);
    if (wave->blocks < 1 || len > 16 * 1024 * 1024 || at > data_len || len > data_len - at)
        goto bad;
    wave->size = (size_t)wave->blocks * wave->block_align;
    wave->data = malloc(wave->size);
    if (!wave->data || fseek(f, (long)data_at + (long)at, SEEK_SET) != 0 || fread(wave->data, 1, wave->size, f) != wave->size) {
        error = "couldn't read the sound";
        goto bad;
    }
    fclose(f);
    return 1;
bad:
    fclose(f);
    free(wave->data);
    memset(wave, 0, sizeof *wave);
    return fail(why, why_len, error);
}

static int clamp16(int v) { return v < -32768 ? -32768 : v > 32767 ? 32767 : v; }

void xact_decode_block(const XactWave *wave, int block, int16_t *stereo)
{
    static const int adapt[16] = {230, 230, 230, 230, 307, 409, 512, 614, 768, 614, 512, 409, 307, 230, 230, 230};
    static const int coef1[7] = {256, 512, 0, 192, 240, 460, 392}, coef2[7] = {0, -256, 0, 64, 0, -208, -232};
    const unsigned char *p = wave->data + (size_t)block * wave->block_align;
    int n = wave->channels, c1[2], c2[2], delta[2], s1[2], s2[2];
    for (int c = 0; c < n; c++) {
        int predictor = p[c] < 7 ? p[c] : 0;
        c1[c] = coef1[predictor];
        c2[c] = coef2[predictor];
        delta[c] = (int16_t)rd16(p + n + 2 * c);
        s1[c] = (int16_t)rd16(p + 3 * n + 2 * c);
        s2[c] = (int16_t)rd16(p + 5 * n + 2 * c);
    }
    for (int c = 0; c < 2; c++) {
        stereo[c] = (int16_t)s2[c % n];
        stereo[2 + c] = (int16_t)s1[c % n];
    }
    p += 7 * n;
    for (int i = 0, total = (wave->block_frames - 2) * n; i < total; i++) {
        int c = i % n, nibble = i & 1 ? p[i / 2] & 15 : p[i / 2] >> 4;
        int predicted = (s1[c] * c1[c] + s2[c] * c2[c]) / 256;
        int sample = clamp16(predicted + (nibble >= 8 ? nibble - 16 : nibble) * delta[c]);
        s2[c] = s1[c];
        s1[c] = sample;
        delta[c] = adapt[nibble] * delta[c] / 256;
        if (delta[c] < 16)
            delta[c] = 16;
        int16_t *out = stereo + 2 * (2 + i / n);
        out[c] = (int16_t)sample;
        if (n == 1)
            out[1] = (int16_t)sample;
    }
}
