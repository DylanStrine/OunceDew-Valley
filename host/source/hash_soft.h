// SPDX-License-Identifier: MIT
#pragma once
#include <stddef.h>
#include <stdint.h>

typedef struct { uint32_t h[4]; uint64_t len; uint8_t buf[64]; } Md5Soft;
typedef struct { uint64_t h[8]; uint64_t len; uint8_t buf[128]; int out_size; } Sha512Soft;

void md5Init(Md5Soft *c);
void md5Update(Md5Soft *c, const void *data, size_t size);
void md5Final(Md5Soft *c, uint8_t out[16]);
void sha512Init(Sha512Soft *c, int is384);
void sha512Update(Sha512Soft *c, const void *data, size_t size);
void sha512Final(Sha512Soft *c, uint8_t *out);
