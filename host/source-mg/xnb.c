// SPDX-License-Identifier: MIT
//
// Reads a Texture2D or a SpriteFont from one of the game's .xnb files (XNA's content format), so the loading
// screen can use the game's own art straight from the SD card instead of shipping any. The game's
// files are LZX-compressed; this is a small LZX decoder written from the format's description
// (window of 64 KiB, as XNA uses, no Intel E8 translation), only as much as XNB needs.

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "xnb.h"

// ---- LZX ----

#define WINDOW_BITS 16
#define WINDOW_SIZE (1u << WINDOW_BITS)
#define POSITION_SLOTS 32 // for a 64 KiB window
#define MAIN_SYMS (256 + POSITION_SLOTS * 8)
#define LENGTH_SYMS 249
#define PRE_SYMS 20
#define ALIGNED_SYMS 8
#define MAX_BITS 16

typedef struct {
    const uint8_t *in;
    size_t pos, len;
    uint32_t buf; // bits waiting, at the top
    int left;
} Bits;

static void bits_init(Bits *b, const uint8_t *in, size_t len)
{
    b->in = in;
    b->len = len;
    b->pos = 0;
    b->buf = 0;
    b->left = 0;
}

// The stream is 16-bit little-endian words, read from the top bit down; words are loaded only
// when needed (that matters where uncompressed blocks realign).
static void bits_ensure(Bits *b, int n)
{
    while (b->left < n) {
        uint32_t w = 0;
        if (b->pos + 1 < b->len)
            w = (uint32_t)b->in[b->pos] | ((uint32_t)b->in[b->pos + 1] << 8);
        b->pos += 2;
        b->buf |= w << (16 - b->left);
        b->left += 16;
    }
}

static uint32_t bits_peek(Bits *b, int n) { bits_ensure(b, n); return n ? b->buf >> (32 - n) : 0; }
static void bits_drop(Bits *b, int n) { b->buf <<= n; b->left -= n; }
static uint32_t bits_read(Bits *b, int n)
{
    if (n == 0)
        return 0;
    uint32_t v = bits_peek(b, n);
    bits_drop(b, n);
    return v;
}

// A canonical Huffman code (shorter codes first, then by symbol), decoded a bit at a time.
typedef struct {
    uint16_t count[MAX_BITS + 1];
    uint16_t symbol[MAIN_SYMS];
    int empty;
} Huff;

static void huff_build(Huff *h, const uint8_t *lens, int n)
{
    uint16_t offs[MAX_BITS + 2];
    memset(h->count, 0, sizeof h->count);
    for (int i = 0; i < n; i++)
        h->count[lens[i]]++;
    h->count[0] = 0;
    h->empty = 1;
    offs[1] = 0;
    for (int i = 1; i <= MAX_BITS; i++) {
        offs[i + 1] = offs[i] + h->count[i];
        if (h->count[i]) h->empty = 0;
    }
    for (int i = 0; i < n; i++)
        if (lens[i])
            h->symbol[offs[lens[i]]++] = (uint16_t)i;
}

static int huff_decode(const Huff *h, Bits *b)
{
    int code = 0, first = 0, index = 0;
    bits_ensure(b, MAX_BITS);
    for (int len = 1; len <= MAX_BITS; len++) {
        code |= (int)bits_read(b, 1);
        int count = h->count[len];
        if (code - count < first)
            return h->symbol[index + (code - first)];
        index += count;
        first += count;
        first <<= 1;
        code <<= 1;
    }
    return -1;
}

typedef struct {
    uint8_t window[WINDOW_SIZE];
    uint32_t wpos;
    uint32_t r0, r1, r2;
    uint8_t main_lens[MAIN_SYMS], length_lens[LENGTH_SYMS], aligned_lens[ALIGNED_SYMS];
    Huff main, length, aligned;
    int block_type;
    uint32_t block_remaining, block_length;
    int header_read;
    uint8_t extra_bits[51];
    uint32_t position_base[51];
} Lzx;

static void lzx_init(Lzx *z)
{
    memset(z, 0, sizeof *z);
    z->r0 = z->r1 = z->r2 = 1;
    for (int i = 0, j = 0; i < 51; i += 2) {
        z->extra_bits[i] = (uint8_t)j;
        if (i + 1 < 51) z->extra_bits[i + 1] = (uint8_t)j;
        if (i != 0 && j < 17) j++;
    }
    for (int i = 0, j = 0; i < 51; i++) {
        z->position_base[i] = (uint32_t)j;
        j += 1 << z->extra_bits[i];
    }
}

// Code lengths [first, last) for a tree, as differences from the previous block's, through a
// small pre-tree.
static int read_lengths(Bits *b, uint8_t *lens, int first, int last)
{
    uint8_t pre_lens[PRE_SYMS];
    Huff pre;
    for (int i = 0; i < PRE_SYMS; i++)
        pre_lens[i] = (uint8_t)bits_read(b, 4);
    huff_build(&pre, pre_lens, PRE_SYMS);
    for (int x = first; x < last;) {
        int z = huff_decode(&pre, b);
        if (z < 0) return 0;
        if (z == 17) {
            int y = (int)bits_read(b, 4) + 4;
            while (y-- && x < last) lens[x++] = 0;
        } else if (z == 18) {
            int y = (int)bits_read(b, 5) + 20;
            while (y-- && x < last) lens[x++] = 0;
        } else if (z == 19) {
            int y = (int)bits_read(b, 1) + 4;
            z = huff_decode(&pre, b);
            if (z < 0) return 0;
            z = lens[x] - z;
            if (z < 0) z += 17;
            while (y-- && x < last) lens[x++] = (uint8_t)z;
        } else {
            z = lens[x] - z;
            if (z < 0) z += 17;
            lens[x++] = (uint8_t)z;
        }
    }
    return 1;
}

// Decompresses one frame (in, in_len) into out_len bytes of out.
static int lzx_frame(Lzx *z, const uint8_t *in, size_t in_len, uint8_t *out, uint32_t out_len)
{
    Bits b;
    bits_init(&b, in, in_len);
    if (!z->header_read) {
        if (bits_read(&b, 1)) { // Intel E8 translation: not used by XNB, skip its size
            bits_read(&b, 16);
            bits_read(&b, 16);
        }
        z->header_read = 1;
    }
    const uint32_t mask = WINDOW_SIZE - 1;
    uint32_t start = z->wpos;
    int64_t togo = out_len;
    while (togo > 0) {
        if (z->block_remaining == 0) {
            if (z->block_type == 3) {
                if (z->block_length & 1) b.pos++; // padding after an odd uncompressed block
                b.buf = 0;
                b.left = 0;
            }
            z->block_type = (int)bits_read(&b, 3);
            uint32_t hi = bits_read(&b, 16), lo = bits_read(&b, 8);
            z->block_remaining = z->block_length = (hi << 8) | lo;
            if (z->block_type == 2) {
                for (int i = 0; i < ALIGNED_SYMS; i++)
                    z->aligned_lens[i] = (uint8_t)bits_read(&b, 3);
                huff_build(&z->aligned, z->aligned_lens, ALIGNED_SYMS);
            }
            if (z->block_type == 1 || z->block_type == 2) {
                if (!read_lengths(&b, z->main_lens, 0, 256) || !read_lengths(&b, z->main_lens, 256, MAIN_SYMS))
                    return 0;
                huff_build(&z->main, z->main_lens, MAIN_SYMS);
                if (!read_lengths(&b, z->length_lens, 0, LENGTH_SYMS))
                    return 0;
                huff_build(&z->length, z->length_lens, LENGTH_SYMS);
            } else if (z->block_type == 3) {
                // realign to 16 bits (a whole word of padding if already aligned), then R0-R2
                bits_ensure(&b, 16);
                if (b.left > 16) b.pos -= 2;
                b.buf = 0;
                b.left = 0;
                if (b.pos + 12 > in_len) return 0;
                z->r0 = in[b.pos] | in[b.pos + 1] << 8 | in[b.pos + 2] << 16 | (uint32_t)in[b.pos + 3] << 24;
                z->r1 = in[b.pos + 4] | in[b.pos + 5] << 8 | in[b.pos + 6] << 16 | (uint32_t)in[b.pos + 7] << 24;
                z->r2 = in[b.pos + 8] | in[b.pos + 9] << 8 | in[b.pos + 10] << 16 | (uint32_t)in[b.pos + 11] << 24;
                b.pos += 12;
            } else {
                return 0;
            }
        }
        int64_t run = z->block_remaining < togo ? z->block_remaining : togo;
        togo -= run;
        z->block_remaining -= (uint32_t)run;
        if (z->block_type == 3) {
            if (b.pos + (size_t)run > in_len) return 0;
            for (int64_t i = 0; i < run; i++)
                z->window[(z->wpos++) & mask] = in[b.pos++];
            continue;
        }
        while (run > 0) {
            int sym = huff_decode(&z->main, &b);
            if (sym < 0) return 0;
            if (sym < 256) {
                z->window[(z->wpos++) & mask] = (uint8_t)sym;
                run--;
                continue;
            }
            sym -= 256;
            uint32_t len = sym & 7;
            if (len == 7) {
                int f = huff_decode(&z->length, &b);
                if (f < 0) return 0;
                len += (uint32_t)f;
            }
            len += 2;
            uint32_t slot = (uint32_t)sym >> 3, off;
            if (slot > 2) {
                int extra = z->extra_bits[slot];
                off = z->position_base[slot] - 2;
                if (z->block_type == 2 && extra >= 3) {
                    if (extra > 3)
                        off += bits_read(&b, extra - 3) << 3;
                    int a = huff_decode(&z->aligned, &b);
                    if (a < 0) return 0;
                    off += (uint32_t)a;
                } else {
                    off += bits_read(&b, extra);
                }
                z->r2 = z->r1;
                z->r1 = z->r0;
                z->r0 = off;
            } else if (slot == 0) {
                off = z->r0;
            } else if (slot == 1) {
                off = z->r1;
                z->r1 = z->r0;
                z->r0 = off;
            } else {
                off = z->r2;
                z->r2 = z->r0;
                z->r0 = off;
            }
            for (uint32_t i = 0; i < len; i++, z->wpos++)
                z->window[z->wpos & mask] = z->window[(z->wpos - off) & mask];
            run -= len;
        }
        if (run < 0) { // a match ran past this block's end: it took bytes from the next one
            if ((uint32_t)-run > z->block_remaining) return 0;
            z->block_remaining -= (uint32_t)-run;
            togo += run;
        }
    }
    for (uint32_t i = 0; i < out_len; i++)
        out[i] = z->window[(start + i) & mask];
    return 1;
}

// ---- XNB ----

static int read_7bit(const uint8_t *d, size_t len, size_t *pos, uint32_t *v)
{
    uint32_t r = 0;
    for (int shift = 0; shift < 35; shift += 7) {
        if (*pos >= len) return 0;
        uint8_t c = d[(*pos)++];
        r |= (uint32_t)(c & 0x7F) << shift;
        if (!(c & 0x80)) { *v = r; return 1; }
    }
    return 0;
}

static uint32_t u32le(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

// The whole file, decompressed, from the list of type readers on. NULL with a reason in why.
static uint8_t *load(const char *path, size_t *len, char *why, size_t why_len)
{
    FILE *f = fopen(path, "rb");
    if (!f) { snprintf(why, why_len, "can't open"); return NULL; }
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *file = size > 14 ? malloc((size_t)size) : NULL;
    if (!file || fread(file, 1, (size_t)size, f) != (size_t)size) {
        fclose(f);
        free(file);
        snprintf(why, why_len, "can't read");
        return NULL;
    }
    fclose(f);
    int ok = 0;
    uint8_t *data = NULL;
    Lzx *z = NULL;
    size_t dlen = 0;
    if (memcmp(file, "XNB", 3) != 0) { snprintf(why, why_len, "not an XNB file"); goto done; }
    uint8_t flags = file[5];
    if (flags & 0x40) { snprintf(why, why_len, "LZ4-compressed XNB isn't supported"); goto done; }
    if (flags & 0x80) {
        dlen = u32le(file + 10);
        data = malloc(dlen);
        z = malloc(sizeof *z);
        if (!data || !z) { snprintf(why, why_len, "out of memory"); goto done; }
        lzx_init(z);
        size_t pos = 14;
        uint32_t done_len = 0;
        while (pos + 2 <= (size_t)size && done_len < dlen) {
            uint32_t frame = 0x8000, block;
            if (file[pos] == 0xFF) {
                if (pos + 5 > (size_t)size) break;
                frame = (uint32_t)file[pos + 1] << 8 | file[pos + 2];
                block = (uint32_t)file[pos + 3] << 8 | file[pos + 4];
                pos += 5;
            } else {
                block = (uint32_t)file[pos] << 8 | file[pos + 1];
                pos += 2;
            }
            if (!block || !frame || pos + block > (size_t)size) break;
            if (frame > dlen - done_len) frame = dlen - done_len;
            if (!lzx_frame(z, file + pos, block, data + done_len, frame)) {
                snprintf(why, why_len, "LZX data is bad at %u of %zu bytes", done_len, dlen);
                goto done;
            }
            pos += block;
            done_len += frame;
        }
        if (done_len != dlen) { snprintf(why, why_len, "LZX data ended early (%u of %zu bytes)", done_len, dlen); goto done; }
    } else {
        dlen = (size_t)size - 10;
        data = malloc(dlen);
        if (!data) { snprintf(why, why_len, "out of memory"); goto done; }
        memcpy(data, file + 10, dlen);
    }
    ok = 1;
done:
    free(file);
    free(z);
    if (!ok) {
        free(data);
        return NULL;
    }
    *len = dlen;
    return data;
}

// Goes past the type readers and shared resources to the object, which must be read by this reader.
static int find_object(const uint8_t *data, size_t dlen, const char *reader, size_t *pos)
{
    size_t p = 0, rn = strlen(reader);
    uint32_t readers, n, shared, type;
    int found = 0;
    if (!read_7bit(data, dlen, &p, &readers)) return 0;
    for (uint32_t i = 0; i < readers; i++) {
        if (!read_7bit(data, dlen, &p, &n) || p + n + 4 > dlen) return 0;
        for (uint32_t k = 0; k + rn <= n && i == 0; k++)
            if (memcmp(data + p + k, reader, rn) == 0) found = 1;
        p += n + 4; // name, version
    }
    if (!found || !read_7bit(data, dlen, &p, &shared) || !read_7bit(data, dlen, &p, &type) || type != 1) return 0;
    *pos = p;
    return 1;
}

int xnb_load_texture(const char *path, unsigned char **rgba, int *width, int *height, char *why, size_t why_len)
{
    *rgba = NULL;
    size_t dlen, p;
    uint8_t *data = load(path, &dlen, why, why_len);
    if (!data)
        return 0;
    int ok = 0;
    if (!find_object(data, dlen, "Texture2DReader", &p)) { snprintf(why, why_len, "not a texture"); goto done; }
    if (p + 20 > dlen) goto bad;
    uint32_t format = u32le(data + p), w = u32le(data + p + 4), h = u32le(data + p + 8), bytes = u32le(data + p + 16); // (12: mip levels)
    p += 20;
    if (format != 0) { snprintf(why, why_len, "texture format %u isn't plain colour", format); goto done; }
    if (!w || !h || w > 8192 || h > 8192 || bytes != w * h * 4 || bytes > dlen - p) goto bad;
    *rgba = malloc(bytes);
    if (!*rgba) { snprintf(why, why_len, "out of memory"); goto done; }
    memcpy(*rgba, data + p, bytes);
    *width = (int)w;
    *height = (int)h;
    ok = 1;
    goto done;
bad:
    snprintf(why, why_len, "unexpected contents");
done:
    free(data);
    return ok;
}

// A SpriteFont: its texture, then lists of where the letters are in it, how they sit in their cells, which
// characters they are, and how far apart they go. Each of those starts with the number of its type reader.
int xnb_load_font(const char *path, XnbFont *font, char *why, size_t why_len)
{
    memset(font, 0, sizeof *font);
    size_t dlen, p;
    uint8_t *data = load(path, &dlen, why, why_len);
    if (!data)
        return 0;
    int ok = 0;
    uint32_t type;
    if (!find_object(data, dlen, "SpriteFontReader", &p)) { snprintf(why, why_len, "not a font"); goto done; }
    if (!read_7bit(data, dlen, &p, &type) || p + 20 > dlen) goto bad;
    uint32_t format = u32le(data + p), w = u32le(data + p + 4), h = u32le(data + p + 8), bytes = u32le(data + p + 16);
    p += 20;
    // 5: DXT3, 4x4 pixels in 16 bytes, of which the first 8 are the pixels' alpha, 4 bits each
    if (format != 5) { snprintf(why, why_len, "font texture format %u isn't DXT3", format); goto done; }
    if (!w || !h || w > 4096 || h > 4096 || w % 4 || h % 4 || bytes != w * h || bytes > dlen - p) goto bad;
    font->alpha = malloc(bytes);
    if (!font->alpha) { snprintf(why, why_len, "out of memory"); goto done; }
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t x = 0; x < w; x++) {
            const uint8_t *block = data + p + ((size_t)(y / 4) * (w / 4) + x / 4) * 16;
            font->alpha[(size_t)y * w + x] = (unsigned char)((block[(y % 4) * 2 + x % 4 / 2] >> (x % 2 * 4) & 15) * 17);
        }
    p += bytes;
    font->width = (int)w;
    font->height = (int)h;

    uint32_t count, n;
    if (!read_7bit(data, dlen, &p, &type) || p + 4 > dlen) goto bad;
    count = u32le(data + p);
    size_t places = p += 4;
    if (count > 0x10000 || (size_t)count * 16 > dlen - p) goto bad;
    p += (size_t)count * 16;
    if (!read_7bit(data, dlen, &p, &type) || p + 4 > dlen || u32le(data + p) != count) goto bad;
    size_t cells = p += 4;
    if ((size_t)count * 16 > dlen - p) goto bad;
    p += (size_t)count * 16;
    if (!read_7bit(data, dlen, &p, &type) || p + 4 > dlen || u32le(data + p) != count) goto bad;
    size_t chars = p += 4;
    for (uint32_t i = 0; i < count; i++) { // UTF-8
        if (p >= dlen) goto bad;
        p += data[p] < 0x80 ? 1 : data[p] < 0xE0 ? 2 : data[p] < 0xF0 ? 3 : 4;
    }
    if (p + 8 > dlen) goto bad;
    memcpy(&font->spacing, data + p + 4, 4); // after the line height
    p += 8;
    if (!read_7bit(data, dlen, &p, &type) || p + 4 > dlen || (n = u32le(data + p)) != count) goto bad;
    p += 4;
    if ((size_t)n * 12 > dlen - p) goto bad;
    for (uint32_t i = 0; i < count; i++) {
        uint8_t c = data[chars];
        if (c >= 32 && c < 127) {
            XnbLetter *l = &font->letters[c - 32];
            uint32_t v[4];
            for (int k = 0; k < 4; k++) v[k] = u32le(data + places + i * 16 + k * 4);
            if (v[0] > w || v[1] > h || v[2] > w - v[0] || v[3] > h - v[1]) goto bad;
            l->x = (int)v[0]; l->y = (int)v[1]; l->w = (int)v[2]; l->h = (int)v[3];
            l->left = (int)u32le(data + cells + i * 16);
            l->top = (int)u32le(data + cells + i * 16 + 4);
            memcpy(&l->before, data + p + i * 12, 4);
            memcpy(&l->wide, data + p + i * 12 + 4, 4);
            memcpy(&l->after, data + p + i * 12 + 8, 4);
        }
        chars += c < 0x80 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4;
    }
    ok = 1;
    goto done;
bad:
    snprintf(why, why_len, "unexpected contents");
done:
    free(data);
    if (!ok) {
        free(font->alpha);
        font->alpha = NULL;
    }
    return ok;
}
