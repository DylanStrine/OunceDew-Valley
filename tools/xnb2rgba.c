// SPDX-License-Identifier: MIT
// Decodes the texture in an .xnb file to raw RGBA (premultiplied, as XNA stores it), for build
// scripts on the Mac (tools/game_icon.sh). Prints "width height". Uses the host's own reader.
//   cc -O2 -o xnb2rgba tools/xnb2rgba.c host/source-mg/xnb.c -Ihost/source-mg
#include <stdio.h>
#include <stdlib.h>
#include "xnb.h"

int main(int argc, char **argv)
{
    if (argc != 3) {
        fprintf(stderr, "usage: xnb2rgba in.xnb out.rgba\n");
        return 2;
    }
    unsigned char *rgba;
    int w, h;
    char why[128];
    if (!xnb_load_texture(argv[1], &rgba, &w, &h, why, sizeof why)) {
        fprintf(stderr, "xnb2rgba: %s: %s\n", argv[1], why);
        return 1;
    }
    FILE *f = fopen(argv[2], "wb");
    if (!f || fwrite(rgba, 1, (size_t)w * h * 4, f) != (size_t)w * h * 4) {
        fprintf(stderr, "xnb2rgba: can't write %s\n", argv[2]);
        return 1;
    }
    fclose(f);
    printf("%d %d\n", w, h);
    free(rgba);
    return 0;
}
