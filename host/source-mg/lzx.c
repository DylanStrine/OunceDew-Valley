// SPDX-License-Identifier: MIT
//
// Unpacks the game's LZX-compressed .xnb files for MonoGame (managed/SwitchTweaks/XnbFiles.cs), whose own
// decoder is C# and reads its input a byte at a time through a Stream. Written from the format's
// description, like the small one in xnb.c for the loading screen, but made for speed: it looks codes up in
// a table, and writes straight into the result, which is also the window that matches copy from.

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define WINDOW_SIZE 65536u
#define MAIN_SYMS (256 + 32 * 8) // 32 position slots for a 64 KiB window
#define LENGTH_SYMS 249
#define PRE_SYMS 20
#define ALIGNED_SYMS 8
#define MAX_BITS 16
#define TABLE_BITS 11

// The stream is 16-bit little-endian words, read from the top bit down.
typedef struct {
    const uint8_t *in;
    size_t pos, len;
    uint64_t buf; // bits waiting, at the top
    int left;
} Bits;

// At least 48 bits waiting: enough for a whole match (16 + 16 + 14 bits, or with an aligned code 16 + 16 + 11 + 7).
static inline void fill(Bits *b)
{
    while (b->left <= 48) {
        uint64_t w = 0; // zeroes past the end: the last codes are followed by a few bits that don't matter
        if (b->pos + 1 < b->len)
            w = (uint64_t)b->in[b->pos] | (uint64_t)b->in[b->pos + 1] << 8;
        b->pos += 2;
        b->buf |= w << (48 - b->left);
        b->left += 16;
    }
}

static inline uint32_t take(Bits *b, int n) // n <= 16, after fill
{
    if (!n)
        return 0;
    uint32_t v = (uint32_t)(b->buf >> (64 - n));
    b->buf <<= n;
    b->left -= n;
    return v;
}

static inline uint32_t bits(Bits *b, int n)
{
    fill(b);
    return take(b, n);
}

// Starts again at a byte position.
static void seek(Bits *b, size_t pos)
{
    b->pos = pos;
    b->buf = 0;
    b->left = 0;
}

// The byte position of the next bit (the word it's in).
static size_t word_at(const Bits *b)
{
    return ((b->pos * 8 - (size_t)b->left) / 16) * 2;
}

// A canonical Huffman code (shorter codes first, then by symbol). Codes of up to TABLE_BITS bits are in the
// table (symbol << 4 | length); longer ones are found by their length.
typedef struct {
    uint16_t table[1 << TABLE_BITS];
    uint32_t limit[MAX_BITS + 2]; // the first 16-bit value past the codes of each length
    int32_t base[MAX_BITS + 1];   // index in symbol of a length's code 0
    uint16_t symbol[MAIN_SYMS];
} Huff;

static int build(Huff *h, const uint8_t *lens, int n)
{
    uint32_t count[MAX_BITS + 1] = {0}, next[MAX_BITS + 1], code = 0, index = 0;
    for (int i = 0; i < n; i++)
        count[lens[i]]++;
    count[0] = 0;
    memset(h->table, 0, sizeof h->table);
    for (int len = 1; len <= MAX_BITS; len++) {
        code <<= 1;
        h->base[len] = (int32_t)index - (int32_t)code;
        next[len] = index;
        index += count[len];
        code += count[len];
        if (code > 1u << len)
            return 0;
        h->limit[len] = code << (MAX_BITS - len);
    }
    for (int i = 0; i < n; i++) {
        int len = lens[i];
        if (!len)
            continue;
        uint32_t at = next[len]++;
        h->symbol[at] = (uint16_t)i;
        if (len <= TABLE_BITS) {
            uint32_t first = (uint32_t)((int32_t)at - h->base[len]) << (TABLE_BITS - len);
            for (uint32_t j = 0; j < 1u << (TABLE_BITS - len); j++)
                h->table[first + j] = (uint16_t)(i << 4 | len);
        }
    }
    return 1;
}

static inline int decode(const Huff *h, Bits *b) // after fill; -1 if there's no such code
{
    uint32_t e = h->table[b->buf >> (64 - TABLE_BITS)];
    if (e) {
        b->buf <<= e & 15;
        b->left -= (int)(e & 15);
        return (int)(e >> 4);
    }
    uint32_t v = (uint32_t)(b->buf >> (64 - MAX_BITS));
    for (int len = TABLE_BITS + 1; len <= MAX_BITS; len++) {
        if (v < h->limit[len]) {
            b->buf <<= len;
            b->left -= len;
            return h->symbol[(int32_t)(v >> (MAX_BITS - len)) + h->base[len]];
        }
    }
    return -1;
}

typedef struct {
    uint32_t r0, r1, r2, block_type, block_remaining, block_length;
    int header_read;
    uint8_t main_lens[MAIN_SYMS], length_lens[LENGTH_SYMS];
    Huff main, length, aligned, pre;
    uint8_t extra_bits[32];
    uint32_t position_base[32];
} Lzx;

// Code lengths [first, last) for a tree, as differences from the previous block's, through a small pre-tree.
static int read_lengths(Lzx *z, Bits *b, uint8_t *lens, int first, int last)
{
    uint8_t pre_lens[PRE_SYMS];
    for (int i = 0; i < PRE_SYMS; i++)
        pre_lens[i] = (uint8_t)bits(b, 4);
    if (!build(&z->pre, pre_lens, PRE_SYMS))
        return 0;
    for (int x = first; x < last;) {
        fill(b);
        int code = decode(&z->pre, b), run = 1;
        if (code < 0)
            return 0;
        if (code == 17 || code == 18) {
            run = code == 17 ? (int)take(b, 4) + 4 : (int)take(b, 5) + 20;
            while (run-- && x < last)
                lens[x++] = 0;
            continue;
        }
        if (code == 19) {
            run = (int)take(b, 1) + 4;
            code = decode(&z->pre, b);
            if (code < 0 || code > 16)
                return 0;
        }
        int len = lens[x] - code;
        if (len < 0)
            len += 17;
        while (run-- && x < last)
            lens[x++] = (uint8_t)len;
    }
    return 1;
}

// One frame: size bytes at out + at. Matches can go back to the start of out.
static int frame(Lzx *z, const uint8_t *in, size_t in_len, uint8_t *out, size_t at, size_t size)
{
    Bits b = {in, 0, in_len, 0, 0};
    if (!z->header_read) {
        if (bits(&b, 1)) // Intel E8 translation isn't used by XNB
            return 0;
        z->header_read = 1;
    }
    const size_t end = at + size;
    while (at < end) {
        if (!z->block_remaining) {
            if (z->block_type == 3 && (z->block_length & 1))
                b.pos++; // padding after an odd uncompressed block (nothing is waiting in the buffer then)
            z->block_type = bits(&b, 3);
            uint32_t high = bits(&b, 16);
            z->block_remaining = z->block_length = high << 8 | bits(&b, 8);
            if (!z->block_remaining)
                return 0;
            if (z->block_type == 2) {
                uint8_t lens[ALIGNED_SYMS];
                for (int i = 0; i < ALIGNED_SYMS; i++)
                    lens[i] = (uint8_t)bits(&b, 3);
                if (!build(&z->aligned, lens, ALIGNED_SYMS))
                    return 0;
            }
            if (z->block_type == 1 || z->block_type == 2) {
                if (!read_lengths(z, &b, z->main_lens, 0, 256) || !read_lengths(z, &b, z->main_lens, 256, MAIN_SYMS) || !build(&z->main, z->main_lens, MAIN_SYMS))
                    return 0;
                if (!read_lengths(z, &b, z->length_lens, 0, LENGTH_SYMS) || !build(&z->length, z->length_lens, LENGTH_SYMS))
                    return 0;
            } else if (z->block_type == 3) {
                size_t p = word_at(&b) + 2; // 1 to 16 bits of padding, then R0 to R2
                if (p + 12 > in_len)
                    return 0;
                memcpy(&z->r0, in + p, 4);
                memcpy(&z->r1, in + p + 4, 4);
                memcpy(&z->r2, in + p + 8, 4);
                seek(&b, p + 12);
            } else {
                return 0;
            }
        }
        size_t stop = end - at < z->block_remaining ? end : at + z->block_remaining;
        const size_t from = at;
        if (z->block_type == 3) {
            if (b.pos + (stop - at) > in_len)
                return 0;
            memcpy(out + at, in + b.pos, stop - at);
            b.pos += stop - at;
            at = stop;
            z->block_remaining -= (uint32_t)(at - from);
            continue;
        }
        while (at < stop) {
            fill(&b);
            int sym = decode(&z->main, &b);
            if (sym < 256) {
                if (sym < 0)
                    return 0;
                out[at++] = (uint8_t)sym;
                continue;
            }
            sym -= 256;
            uint32_t len = sym & 7, slot = (uint32_t)sym >> 3, off;
            if (len == 7) {
                int more = decode(&z->length, &b);
                if (more < 0)
                    return 0;
                len += (uint32_t)more;
            }
            len += 2;
            if (slot > 2) {
                int extra = z->extra_bits[slot];
                off = z->position_base[slot] - 2;
                if (z->block_type == 2 && extra >= 3) {
                    off += take(&b, extra - 3) << 3;
                    int low = decode(&z->aligned, &b);
                    if (low < 0)
                        return 0;
                    off += (uint32_t)low;
                } else {
                    off += take(&b, extra);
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
            if (!off || off > at || off > WINDOW_SIZE || len > end - at)
                return 0;
            uint8_t *to = out + at;
            const uint8_t *source = to - off;
            at += len;
            if (off >= 16 && end - at >= 16) { // a little too much, which the next symbols write over
                for (int32_t left = (int32_t)len; left > 0; left -= 16, to += 16, source += 16)
                    memcpy(to, source, 16);
            } else if (off == 1) {
                memset(to, *source, len);
            } else {
                while (len--)
                    *to++ = *source++;
            }
        }
        if (at - from > z->block_remaining)
            return 0;
        z->block_remaining -= (uint32_t)(at - from);
    }
    return 1;
}

// An .xnb file's compressed part, unpacked into out. 1 if it came to exactly out_len bytes; with 0 the caller
// lets MonoGame's own decoder try.
int32_t switch2host_lzx_unpack(const uint8_t *in, int32_t in_len, uint8_t *out, int32_t out_len)
{
    if (!in || !out || in_len <= 0 || out_len <= 0)
        return 0;
    Lzx *z = calloc(1, sizeof *z);
    if (!z)
        return 0;
    z->r0 = z->r1 = z->r2 = 1;
    for (uint32_t i = 0, base = 0; i < 32; i++) {
        z->extra_bits[i] = (uint8_t)(i < 4 ? 0 : i / 2 - 1);
        z->position_base[i] = base;
        base += 1u << z->extra_bits[i];
    }
    size_t pos = 0, done = 0, n = (size_t)in_len, total = (size_t)out_len;
    int ok = 1;
    while (ok && pos + 2 <= n && done < total) {
        size_t size = 32768, packed;
        if (in[pos] == 0xFF) {
            if (pos + 5 > n)
                break;
            size = (size_t)in[pos + 1] << 8 | in[pos + 2];
            packed = (size_t)in[pos + 3] << 8 | in[pos + 4];
            pos += 5;
        } else {
            packed = (size_t)in[pos] << 8 | in[pos + 1];
            pos += 2;
        }
        if (!size || !packed)
            break;
        ok = packed <= n - pos && size <= total - done && frame(z, in + pos, packed, out, done, size);
        pos += packed;
        done += size;
    }
    free(z);
    return ok && done == total;
}
