// SPDX-License-Identifier: MIT
#pragma once
#include <stddef.h>
#include <stdint.h>

// One wave from the game's XACT sound banks, still MS-ADPCM compressed (as the game stores its
// music and ambience); decoded a block at a time.
typedef struct {
    unsigned char *data;
    size_t size;
    int channels, rate;
    int block_align;   // bytes a block
    int block_frames;  // sample frames a block
    int blocks;
} XactWave;

// Finds the wave a cue plays ("ocean") through dir/Sound Bank.xsb and reads only that wave from
// its .xwb. Returns 1 on success (free wave->data when done); 0 with a reason in why.
int xact_load_wave(const char *dir, const char *cue, XactWave *wave, char *why, size_t why_len);

// Decodes one block to interleaved stereo (mono is doubled): block_frames frames.
void xact_decode_block(const XactWave *wave, int block, int16_t *stereo);
