// SPDX-License-Identifier: MIT
#pragma once
#include <stddef.h>

// Loads the Texture2D in an .xnb file (plain or LZX-compressed) as RGBA, colour premultiplied
// (as XNA stores it). Returns 1 on success (free *rgba when done); 0 with a reason in why.
int xnb_load_texture(const char *path, unsigned char **rgba, int *width, int *height, char *why, size_t why_len);
