// SPDX-License-Identifier: MIT
//
// libSystem.Security.Cryptography.Native.Apple, the hashing part.
//
// Our runtime is the osx-arm64 pack, so MD5/SHA/HMAC (SMAPI hashes files at startup; mods and
// libraries hash too) go to Apple's crypto shim, which the console doesn't have. These give the
// same entry points over libnx's SHA-1/SHA-256 and our own MD5 and SHA-384/512 (hash_soft.c).
// Return values follow the Apple shim: 1 for success; a NULL context for an unknown algorithm.

#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "hash_soft.h"

#ifdef __SWITCH__
#include <switch.h>
#define random_fill(p, n) randomGet((p), (n))
#else // a Mac build, for tests
#include <CommonCrypto/CommonDigest.h>
#include <Security/SecRandom.h>
typedef CC_SHA1_CTX Sha1Context;
typedef CC_SHA256_CTX Sha256Context;
#define sha1ContextCreate(c) CC_SHA1_Init(c)
#define sha1ContextUpdate(c, p, n) CC_SHA1_Update((c), (p), (CC_LONG)(n))
#define sha1ContextGetHash(c, o) CC_SHA1_Final((unsigned char *)(o), (c))
#define sha256ContextCreate(c) CC_SHA256_Init(c)
#define sha256ContextUpdate(c, p, n) CC_SHA256_Update((c), (p), (CC_LONG)(n))
#define sha256ContextGetHash(c, o) CC_SHA256_Final((unsigned char *)(o), (c))
#define random_fill(p, n) (void)SecRandomCopyBytes(kSecRandomDefault, (n), (p))
#endif

// PAL_HashAlgorithm (src/native/libs/System.Security.Cryptography.Native.Apple/pal_digest.h)
enum { AlgUnknown = 0, AlgMd5 = 1, AlgSha1 = 2, AlgSha256 = 3, AlgSha384 = 4, AlgSha512 = 5 };

typedef struct {
    int alg;
    union { Md5Soft md5; Sha1Context sha1; Sha256Context sha256; Sha512Soft sha512; } u;
} Digest;

static int digest_size(int alg)
{
    switch (alg) {
    case AlgMd5: return 16;
    case AlgSha1: return 20;
    case AlgSha256: return 32;
    case AlgSha384: return 48;
    case AlgSha512: return 64;
    default: return 0;
    }
}

static int block_size(int alg) { return alg == AlgSha384 || alg == AlgSha512 ? 128 : 64; }

static void d_init(Digest *d)
{
    switch (d->alg) {
    case AlgMd5: md5Init(&d->u.md5); break;
    case AlgSha1: sha1ContextCreate(&d->u.sha1); break;
    case AlgSha256: sha256ContextCreate(&d->u.sha256); break;
    case AlgSha384: sha512Init(&d->u.sha512, 1); break;
    case AlgSha512: sha512Init(&d->u.sha512, 0); break;
    }
}

static void d_update(Digest *d, const void *p, size_t n)
{
    if (!n) return;
    switch (d->alg) {
    case AlgMd5: md5Update(&d->u.md5, p, n); break;
    case AlgSha1: sha1ContextUpdate(&d->u.sha1, p, n); break;
    case AlgSha256: sha256ContextUpdate(&d->u.sha256, p, n); break;
    default: sha512Update(&d->u.sha512, p, n); break;
    }
}

// Writes the hash; the context is used up (call d_init to reuse).
static void d_final(Digest *d, uint8_t *out)
{
    switch (d->alg) {
    case AlgMd5: md5Final(&d->u.md5, out); break;
    case AlgSha1: sha1ContextGetHash(&d->u.sha1, out); break;
    case AlgSha256: sha256ContextGetHash(&d->u.sha256, out); break;
    default: sha512Final(&d->u.sha512, out); break;
    }
}

/* ---- digests ---- */

static void *digest_create(int alg, int32_t *size)
{
    int n = digest_size(alg);
    if (size) *size = n;
    if (!n) return NULL;
    Digest *d = calloc(1, sizeof *d);
    if (!d) return NULL;
    d->alg = alg;
    d_init(d);
    return d;
}

static int32_t digest_update(Digest *d, const uint8_t *p, int32_t n)
{
    if (!d || n < 0 || (n && !p)) return -1;
    d_update(d, p, (size_t)n);
    return 1;
}

static int32_t digest_final(Digest *d, uint8_t *out, int32_t cb)
{
    if (!d || !out || cb < digest_size(d->alg)) return -1;
    d_final(d, out);
    d_init(d);
    return 1;
}

static int32_t digest_current(Digest *d, uint8_t *out, int32_t cb)
{
    if (!d || !out || cb < digest_size(d->alg)) return -1;
    Digest copy = *d;
    d_final(&copy, out);
    return 1;
}

static int32_t digest_one_shot(int alg, const uint8_t *p, int32_t n, uint8_t *out, int32_t cb, int32_t *size)
{
    int s = digest_size(alg);
    if (size) *size = s;
    if (!s || !out || cb < s || n < 0) return -1;
    Digest d = {.alg = alg};
    d_init(&d);
    d_update(&d, p, (size_t)n);
    d_final(&d, out);
    return 1;
}

static int32_t digest_reset(Digest *d)
{
    if (!d) return -1;
    d_init(d);
    return 1;
}

static void *digest_clone(Digest *d)
{
    if (!d) return NULL;
    Digest *c = malloc(sizeof *c);
    if (c) *c = *d;
    return c;
}

static void digest_free(Digest *d) { free(d); }

/* ---- HMAC (RFC 2104) ---- */

typedef struct {
    int alg;
    Digest inner, outer;          // running inner hash; outer hash keyed and waiting
    Digest inner_start, outer_start;
} Hmac;

static void *hmac_create(int alg, int32_t *size)
{
    int n = digest_size(alg);
    if (size) *size = n;
    if (!n) return NULL;
    Hmac *h = calloc(1, sizeof *h);
    if (!h) return NULL;
    h->alg = alg;
    return h;
}

static int32_t hmac_init(Hmac *h, const uint8_t *key, int32_t keylen)
{
    if (!h || keylen < 0) return -1;
    int bs = block_size(h->alg);
    uint8_t k[128] = {0}, pad[128];
    Digest d = {.alg = h->alg};
    if (keylen > bs) {
        d_init(&d);
        d_update(&d, key, (size_t)keylen);
        d_final(&d, k);
    } else if (keylen) {
        memcpy(k, key, (size_t)keylen);
    }
    for (int i = 0; i < bs; i++) pad[i] = k[i] ^ 0x36;
    h->inner_start.alg = h->alg;
    d_init(&h->inner_start);
    d_update(&h->inner_start, pad, (size_t)bs);
    for (int i = 0; i < bs; i++) pad[i] = k[i] ^ 0x5c;
    h->outer_start.alg = h->alg;
    d_init(&h->outer_start);
    d_update(&h->outer_start, pad, (size_t)bs);
    h->inner = h->inner_start;
    h->outer = h->outer_start;
    return 1;
}

static int32_t hmac_update(Hmac *h, const uint8_t *p, int32_t n)
{
    if (!h || n < 0 || (n && !p)) return -1;
    d_update(&h->inner, p, (size_t)n);
    return 1;
}

static void hmac_result(const Hmac *h, uint8_t *out)
{
    uint8_t ih[64];
    Digest inner = h->inner, outer = h->outer;
    d_final(&inner, ih);
    d_update(&outer, ih, (size_t)digest_size(h->alg));
    d_final(&outer, out);
}

static int32_t hmac_final(Hmac *h, uint8_t *out, int32_t cb)
{
    if (!h || !out || cb < digest_size(h->alg)) return -1;
    hmac_result(h, out);
    h->inner = h->inner_start;
    h->outer = h->outer_start;
    return 1;
}

static int32_t hmac_current(Hmac *h, uint8_t *out, int32_t cb)
{
    if (!h || !out || cb < digest_size(h->alg)) return -1;
    hmac_result(h, out);
    return 1;
}

static int32_t hmac_one_shot(int alg, const uint8_t *key, int32_t keylen, const uint8_t *p, int32_t n,
                             uint8_t *out, int32_t cb, int32_t *size)
{
    int s = digest_size(alg);
    if (size) *size = s;
    if (!s || !out || cb < s || n < 0) return -1;
    Hmac h = {.alg = alg};
    hmac_init(&h, key, keylen);
    d_update(&h.inner, p, (size_t)n);
    hmac_result(&h, out);
    return 1;
}

static void *hmac_clone(Hmac *h)
{
    if (!h) return NULL;
    Hmac *c = malloc(sizeof *c);
    if (c) *c = *h;
    return c;
}

static void hmac_free(Hmac *h) { free(h); }

static int32_t get_random_bytes(uint8_t *p, int32_t n, int32_t *error)
{
    if (error) *error = 0;
    if (n > 0) random_fill(p, (size_t)n);
    return 1;
}

void *apple_crypto_resolve(const char *name)
{
    static const struct { const char *name; void *fn; } table[] = {
        {"AppleCryptoNative_DigestCreate", (void *)digest_create},
        {"AppleCryptoNative_DigestUpdate", (void *)digest_update},
        {"AppleCryptoNative_DigestFinal", (void *)digest_final},
        {"AppleCryptoNative_DigestCurrent", (void *)digest_current},
        {"AppleCryptoNative_DigestOneShot", (void *)digest_one_shot},
        {"AppleCryptoNative_DigestReset", (void *)digest_reset},
        {"AppleCryptoNative_DigestClone", (void *)digest_clone},
        {"AppleCryptoNative_DigestFree", (void *)digest_free},
        {"AppleCryptoNative_HmacCreate", (void *)hmac_create},
        {"AppleCryptoNative_HmacInit", (void *)hmac_init},
        {"AppleCryptoNative_HmacUpdate", (void *)hmac_update},
        {"AppleCryptoNative_HmacFinal", (void *)hmac_final},
        {"AppleCryptoNative_HmacCurrent", (void *)hmac_current},
        {"AppleCryptoNative_HmacOneShot", (void *)hmac_one_shot},
        {"AppleCryptoNative_HmacClone", (void *)hmac_clone},
        {"AppleCryptoNative_HmacFree", (void *)hmac_free},
        {"AppleCryptoNative_GetRandomBytes", (void *)get_random_bytes},
    };
    for (size_t i = 0; i < sizeof table / sizeof table[0]; i++)
        if (strcmp(name, table[i].name) == 0)
            return table[i].fn;
    return NULL;
}
