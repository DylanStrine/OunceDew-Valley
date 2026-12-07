// SPDX-License-Identifier: MIT
// The loading screen's progress bar (boot_progress.c).
#pragma once
#include <stdint.h>

#define BOOT_BOXES 200
typedef struct { int x, y, w, h; unsigned char r, g, b; } BootBox;

void boot_progress_start(int smapi);
int boot_progress_art(const unsigned char *cursors, int width, int height); // Content/LooseSprites/Cursors.xnb, RGBA
int boot_progress_wants_files(void);
void boot_progress_file(int64_t bytes);
int boot_progress_boxes(BootBox *out, int width, int height); // up to BOOT_BOXES
void boot_progress_full(void);
void boot_progress_end(void);
void switch2host_boot_progress(int stage, int done, int total);
