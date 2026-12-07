// SPDX-License-Identifier: MIT
#pragma once
#include <stddef.h>

// Loads the Texture2D in an .xnb file (plain or LZX-compressed) as RGBA, colour premultiplied
// (as XNA stores it). Returns 1 on success (free *rgba when done); 0 with a reason in why.
int xnb_load_texture(const char *path, unsigned char **rgba, int *width, int *height, char *why, size_t why_len);

// The SpriteFont in an .xnb file, only its plain ASCII letters (from the space on). x, y, w, h: where a
// letter is in the picture; left, top: where that goes in the line; before, wide, after: how far it moves
// the next one, with the font's spacing between two. Free alpha when done.
typedef struct { int x, y, w, h, left, top; float before, wide, after; } XnbLetter;
typedef struct { unsigned char *alpha; int width, height; float spacing; XnbLetter letters[95]; } XnbFont;
int xnb_load_font(const char *path, XnbFont *font, char *why, size_t why_len);
