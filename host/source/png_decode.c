// "Switch2Host" PNG decoding for SMAPI: mods' PNG files decoded in C with the devkit's libpng
// (1.6, NEON filters) instead of by the managed StbImageSharp copy in MonoGame.Framework, which
// is slow on this CPU. SMAPI's ModContentManager calls png_info for the size, allocates the pixel
// array, and calls png_decode to fill it with premultiplied RGBA (the same transforms and rounding
// as the managed path: 8 bits per channel, palette/gray/tRNS expanded, no gamma correction). Any
// failure makes SMAPI fall back to the managed decoder.
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <setjmp.h>
#include <png.h>

static __thread char g_png_error[160];

static void set_error(const char *message)
{
    strncpy(g_png_error, message ? message : "unknown", sizeof(g_png_error) - 1);
    g_png_error[sizeof(g_png_error) - 1] = 0;
}

// The size from the IHDR chunk, which the PNG format puts first.
int switch2host_png_info(const uint8_t *data, int length, int *width, int *height)
{
    if (!data || length < 24 || !width || !height || png_sig_cmp(data, 0, 8) != 0 || memcmp(data + 12, "IHDR", 4) != 0) {
        set_error("not a PNG file");
        return 0;
    }
    uint32_t w = ((uint32_t)data[16] << 24) | ((uint32_t)data[17] << 16) | ((uint32_t)data[18] << 8) | data[19];
    uint32_t h = ((uint32_t)data[20] << 24) | ((uint32_t)data[21] << 16) | ((uint32_t)data[22] << 8) | data[23];
    if (w == 0 || h == 0 || w > 0x7fffffff || h > 0x7fffffff) {
        set_error("bad image size");
        return 0;
    }
    *width = (int)w;
    *height = (int)h;
    return 1;
}

typedef struct { const uint8_t *data; size_t length, offset; } png_source;

static void read_memory(png_structp png, png_bytep out, size_t count)
{
    png_source *source = (png_source *)png_get_io_ptr(png);
    if (source->length - source->offset < count)
        png_error(png, "file ends early");
    memcpy(out, source->data + source->offset, count);
    source->offset += count;
}

static void on_error(png_structp png, png_const_charp message)
{
    set_error(message);
    png_longjmp(png, 1);
}

static void on_warning(png_structp png, png_const_charp message)
{
    (void)png; (void)message;
}

int switch2host_png_decode(const uint8_t *data, int length, uint8_t *pixels, int64_t pixels_length)
{
    if (!data || length <= 0 || !pixels) {
        set_error("bad arguments");
        return 0;
    }
    png_structp png = png_create_read_struct(PNG_LIBPNG_VER_STRING, NULL, on_error, on_warning);
    if (!png) {
        set_error("out of memory");
        return 0;
    }
    png_infop info = png_create_info_struct(png);
    if (!info) {
        png_destroy_read_struct(&png, NULL, NULL);
        set_error("out of memory");
        return 0;
    }
    png_bytep *volatile rows = NULL;
    if (setjmp(png_jmpbuf(png))) {
        free((void *)rows);
        png_destroy_read_struct(&png, &info, NULL);
        return 0;
    }

    png_source source = { data, (size_t)length, 0 };
    png_set_read_fn(png, &source, read_memory);
    png_set_benign_errors(png, 1);
    png_set_crc_action(png, PNG_CRC_QUIET_USE, PNG_CRC_QUIET_USE);
    png_read_info(png, info);

    png_uint_32 width = png_get_image_width(png, info);
    png_uint_32 height = png_get_image_height(png, info);
    int depth = png_get_bit_depth(png, info);
    int color = png_get_color_type(png, info);
    if ((int64_t)width * height * 4 != pixels_length)
        png_error(png, "size doesn't match png_info");

    if (color == PNG_COLOR_TYPE_PALETTE)
        png_set_palette_to_rgb(png);
    if (color == PNG_COLOR_TYPE_GRAY && depth < 8)
        png_set_expand_gray_1_2_4_to_8(png);
    if (png_get_valid(png, info, PNG_INFO_tRNS))
        png_set_tRNS_to_alpha(png);
    if (depth == 16)
        png_set_strip_16(png);
    if (color == PNG_COLOR_TYPE_GRAY || color == PNG_COLOR_TYPE_GRAY_ALPHA)
        png_set_gray_to_rgb(png);
    if (!(color & PNG_COLOR_MASK_ALPHA) && !png_get_valid(png, info, PNG_INFO_tRNS))
        png_set_filler(png, 0xff, PNG_FILLER_AFTER);
    png_set_interlace_handling(png);
    png_read_update_info(png, info);
    if (png_get_rowbytes(png, info) != (size_t)width * 4)
        png_error(png, "unexpected row size after transforms");

    rows = (png_bytep *)malloc(sizeof(png_bytep) * height);
    if (!rows)
        png_error(png, "out of memory");
    for (png_uint_32 y = 0; y < height; y++)
        rows[y] = pixels + (size_t)y * width * 4;
    png_read_image(png, rows);
    free((void *)rows);
    rows = NULL;
    png_destroy_read_struct(&png, &info, NULL);

    // premultiply alpha in place, rounding as SkiaSharp's SKPMColor.PreMultiply does
    uint8_t *p = pixels;
    for (int64_t i = 0; i < pixels_length; i += 4, p += 4) {
        unsigned a = p[3];
        if (a == 255)
            continue;
        if (a == 0) {
            p[0] = p[1] = p[2] = 0;
            continue;
        }
        p[0] = (uint8_t)((p[0] * a + 127) / 255);
        p[1] = (uint8_t)((p[1] * a + 127) / 255);
        p[2] = (uint8_t)((p[2] * a + 127) / 255);
    }
    return 1;
}

// Why the last call on this thread failed.
const char *switch2host_png_error(void)
{
    return g_png_error[0] ? g_png_error : "unknown";
}
