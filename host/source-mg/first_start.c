// SPDX-License-Identifier: MIT
//
// Two things for people who install the release zip, without a build of their own.
//
// The game's files: players copy the game's whole Contents folder to /switch/stardew. What the app needs is moved
// out of it: some files of Contents/MacOS, and Content and App.icns of Contents/Resources. Once nothing is missing,
// the rest, which is only for Macs, is deleted. Two things in it are kept: MacOS/Mods (the player's mods on their
// Mac) and a Content folder that was replaced, if Contents was copied again later (a game update).
// It also works if they copied MacOS and Resources, or everything in MacOS. Then the files for Macs go to mac-only/
// first, and are deleted from there. (SMAPI would look at .NET's files there instead of those in runtime/.)
//
// The icon in hbmenu: the release has a plain one, since the game's art can't be shared. If there's an App.icns
// (the game's Mac icon, from Contents/Resources), stardew.nro gets an icon made from it. The icon is in the
// "asset" part at the end of an .nro, and a small header says where: the new one is added to the end of the
// file, read back, and only then does the header point to it. The program itself is never touched.
// Each update brings a new stardew.nro, which gets the icon at its first start.

#if defined(HOST_APP_STARDEW) || defined(FIRST_START_TEST)

#include <dirent.h>
#include <setjmp.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>
#include <jpeglib.h>

#ifndef APP
#define APP "/switch/stardew/"
#endif
#define SIZE 256
#define MARK "OunceDew-Valley: made from App.icns"

static int exists(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0;
}

// The game's files the app needs. "Stardew Valley.dll" is last: it's there once all are.
static const struct { const char *name; int optional; } g_files[] = {
    {"StardewValley.GameData.dll", 0}, {"MonoGame.Framework.dll", 0}, {"xTile.dll", 0}, {"Lidgren.Network.dll", 0},
    {"BmFont.dll", 0}, {"SkiaSharp.dll", 0}, {"TextCopy.dll", 1}, {"Steamworks.NET.dll", 0}, {"GalaxyCSharp.dll", 0},
    {"System.Data.HashFunction.Core.dll", 0}, {"System.Data.HashFunction.Interfaces.dll", 0},
    {"System.Data.HashFunction.xxHash.dll", 0}, {"Microsoft.Extensions.DependencyInjection.Abstractions.dll", 0},
    {"Stardew Valley.deps.json", 0}, {"Stardew Valley.dll", 0},
};
static const char *const g_mac_folders[] = {APP "MacOS/", APP "Contents/MacOS/"};
static const char *const g_resources[] = {APP "Resources/", APP "Contents/Resources/"};

// Replaces the file that's there, if any. Returns 1 if it was moved.
static int move_file(const char *from, const char *to)
{
    char old[520];
    if (!exists(from))
        return 0;
    snprintf(old, sizeof old, "%s.old", to);
    int had = exists(to);
    if (had) {
        remove(old);
        if (rename(to, old) != 0) {
            printf("first start: can't replace %s\n", to);
            return 0;
        }
    }
    if (rename(from, to) != 0) {
        printf("first start: can't move %s\n", from);
        if (had)
            rename(old, to);
        return 0;
    }
    if (had)
        remove(old);
    return 1;
}

static int ends_with(const char *s, const char *end)
{
    size_t n = strlen(s), m = strlen(end);
    return n >= m && strcasecmp(s + n - m, end) == 0;
}

static int only_for_macs(const char *name)
{
    if (strcmp(name, "createdump") == 0 || ends_with(name, ".dylib") || ends_with(name, ".so") || strstr(name, ".so."))
        return 1;
    if (!ends_with(name, ".dll") || strcasecmp(name, "StardewLauncher.dll") == 0 || strcasecmp(name, "StardewModdingAPI.dll") == 0)
        return 0;
    for (size_t i = 0; i < sizeof g_files / sizeof *g_files; i++) {
        if (strcasecmp(name, g_files[i].name) == 0)
            return 0;
    }
    return 1;
}

static void put_mac_files_away(void)
{
    static char names[512][96]; // first the list, since moving files can confuse readdir
    int count = 0, moved = 0;
    DIR *d = opendir(APP);
    if (!d)
        return;
    for (struct dirent *e; count < 512 && (e = readdir(d));) {
        if (strlen(e->d_name) < sizeof names[0] && only_for_macs(e->d_name))
            strcpy(names[count++], e->d_name);
    }
    closedir(d);
    if (!count)
        return;
    mkdir(APP "mac-only", 0777);
    for (int i = 0; i < count; i++) {
        char from[512], to[512];
        snprintf(from, sizeof from, APP "%s", names[i]);
        snprintf(to, sizeof to, APP "mac-only/%s", names[i]);
        if (exists(to))
            remove(to); // from an earlier copy
        moved += rename(from, to) == 0;
    }
    printf("first start: moved %d of %d files that are only for Macs to " APP "mac-only\n", moved, count);
}

static int keep_in_macos(const char *name)
{
    for (size_t i = 0; i < sizeof g_files / sizeof *g_files; i++) {
        if (strcasecmp(name, g_files[i].name) == 0)
            return 1; // couldn't be moved
    }
    return strcasecmp(name, "Mods") == 0;
}

static int keep_in_resources(const char *name)
{
    return strncasecmp(name, "Content", 7) == 0 || strcasecmp(name, "App.icns") == 0;
}

static int keep_in_contents(const char *name) // these two are done before
{
    return strcasecmp(name, "MacOS") == 0 || strcasecmp(name, "Resources") == 0;
}

// Deletes what's in a folder, except what "keep" says, and then the folder if it's empty. Returns how many files.
static int delete_folder(const char *folder, int (*keep)(const char *name))
{
    enum { BATCH = 64 }; // first some names, then deleting them, since that can confuse readdir
    char (*names)[256] = malloc(BATCH * sizeof *names);
    int files = 0, progress = names != NULL;
    while (progress) {
        int count = 0;
        progress = 0;
        DIR *d = opendir(folder);
        if (!d)
            break;
        for (struct dirent *e; count < BATCH && (e = readdir(d));) {
            if (strcmp(e->d_name, ".") != 0 && strcmp(e->d_name, "..") != 0 && strlen(e->d_name) < sizeof *names && !(keep && keep(e->d_name)))
                strcpy(names[count++], e->d_name);
        }
        closedir(d);
        for (int i = 0; i < count; i++) {
            char path[1024];
            struct stat st;
            if (snprintf(path, sizeof path, "%s/%s", folder, names[i]) >= (int)sizeof path || lstat(path, &st) != 0)
                continue;
            if (S_ISDIR(st.st_mode)) {
                files += delete_folder(path, NULL);
                progress |= !exists(path);
            } else if (unlink(path) == 0) {
                files++;
                progress = 1;
            }
        }
    }
    free(names);
    rmdir(folder); // only works if it's empty
    return files;
}

static void delete_mac_files(void)
{
    static const struct { const char *folder; int (*keep)(const char *name); } folders[] = {
        {APP "mac-only", NULL}, {APP "MacOS", keep_in_macos}, {APP "Resources", keep_in_resources},
        {APP "Contents/MacOS", keep_in_macos}, {APP "Contents/Resources", keep_in_resources}, {APP "Contents", keep_in_contents},
    };
    int files = 0;
    for (size_t i = 0; i < sizeof folders / sizeof *folders; i++) {
        if (exists(folders[i].folder))
            files += delete_folder(folders[i].folder, folders[i].keep);
    }
    if (files)
        printf("first start: deleted %d files that are only for Macs\n", files);
}

// Returns 0 if everything is there, else 1 with what's missing in text.
int first_start_files(char *text, size_t length)
{
    char from[512], to[512];
    int moved = 0;
    for (int d = 0; d < 2; d++) {
        // before "Stardew Valley.dll", so that an interrupted start goes on with all of it the next time
        snprintf(from, sizeof from, "%sContent", g_resources[d]);
        if (exists(from)) {
            // an older one goes where this one was, next to it
            int had = exists(APP "Content"), ready = !had;
            for (int i = 1; had && !ready && i < 10; i++) {
                snprintf(to, sizeof to, "%sContent-old%d", g_resources[d], i);
                ready = !exists(to) && rename(APP "Content", to) == 0;
            }
            if (ready && rename(from, APP "Content") == 0) {
                moved++;
            } else {
                printf("first start: can't move %s\n", from);
                if (had && ready)
                    rename(to, APP "Content");
            }
        }
        snprintf(from, sizeof from, "%sApp.icns", g_resources[d]);
        moved += move_file(from, APP "App.icns");
        for (size_t i = 0; i < sizeof g_files / sizeof *g_files; i++) {
            snprintf(from, sizeof from, "%s%s", g_mac_folders[d], g_files[i].name);
            snprintf(to, sizeof to, APP "%s", g_files[i].name);
            moved += move_file(from, to);
        }
    }
    if (moved)
        printf("first start: moved %d of the game's files and folders into place\n", moved);

    put_mac_files_away();

    size_t n = 0;
    text[0] = 0;
    for (size_t i = 0; i < sizeof g_files / sizeof *g_files && n < length; i++) {
        snprintf(to, sizeof to, APP "%s", g_files[i].name);
        if (!g_files[i].optional && !exists(to))
            n += (size_t)snprintf(text + n, length - n, "%s\n", g_files[i].name);
    }
    if (!exists(APP "Content") && n < length)
        n += (size_t)snprintf(text + n, length - n, "Content (the whole folder)\n");
    if (n)
        printf("first start: missing from " APP ":\n%s", text);
    else
        delete_mac_files();
    return n != 0;
}

static uint32_t big32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

// The icon's 32x32 version (RGBA): il32, run-length coded one colour after the other, and its mask l8mk.
static int read_icns(const uint8_t *d, size_t length, uint8_t *out)
{
    const uint8_t *colour = NULL, *mask = NULL;
    size_t colour_length = 0;
    if (length < 8 || memcmp(d, "icns", 4) != 0)
        return 0;
    for (size_t i = 8; i + 8 <= length;) {
        size_t n = big32(d + i + 4);
        if (n < 8 || n > length - i)
            return 0;
        if (memcmp(d + i, "il32", 4) == 0) {
            colour = d + i + 8;
            colour_length = n - 8;
        } else if (memcmp(d + i, "l8mk", 4) == 0 && n == 8 + 32 * 32) {
            mask = d + i + 8;
        }
        i += n;
    }
    if (!colour || !mask)
        return 0;
    size_t at = 0;
    for (int c = 0; c < 3; c++) {
        for (int done = 0; done < 32 * 32;) {
            if (at >= colour_length)
                return 0;
            int b = colour[at++], run = b >= 0x80, n = run ? b - 125 : b + 1;
            if (n > 32 * 32 - done || (size_t)(run ? 1 : n) > colour_length - at)
                return 0;
            for (int i = 0; i < n; i++)
                out[(done++) * 4 + c] = colour[run ? at : at + (size_t)i];
            at += run ? 1 : (size_t)n;
        }
    }
    for (int i = 0; i < 32 * 32; i++)
        out[i * 4 + 3] = mask[i];
    return 1;
}

typedef struct { struct jpeg_error_mgr manager; jmp_buf back; } JpegError;
static void jpeg_failed(j_common_ptr info) { longjmp(((JpegError *)info->err)->back, 1); }

// The icon, 8 times as big, on the loading screen's colours, as a JPEG (free() it).
static unsigned char *make_jpeg(const uint8_t *icon, unsigned long *length)
{
    static const int top[3] = {0x00, 0xa2, 0xff}, bottom[3] = {0x2b, 0x42, 0x88};
    unsigned char *volatile result = NULL;
    unsigned char *data = NULL;
    uint8_t row[SIZE * 3];
    JSAMPROW rows[1] = {row};
    struct jpeg_compress_struct info;
    JpegError error;
    *length = 0;
    info.err = jpeg_std_error(&error.manager);
    error.manager.error_exit = jpeg_failed;
    if (setjmp(error.back) == 0) {
        jpeg_create_compress(&info);
        jpeg_mem_dest(&info, &data, length);
        info.image_width = info.image_height = SIZE;
        info.input_components = 3;
        info.in_color_space = JCS_RGB;
        jpeg_set_defaults(&info);
        jpeg_set_quality(&info, 95, TRUE);
        jpeg_start_compress(&info, TRUE);
        jpeg_write_marker(&info, JPEG_COM, (const JOCTET *)MARK, sizeof MARK - 1);
        for (int y = 0; y < SIZE; y++) {
            for (int x = 0; x < SIZE; x++) {
                const uint8_t *p = icon + (y / 8 * 32 + x / 8) * 4;
                for (int c = 0; c < 3; c++) {
                    int back = top[c] + (bottom[c] - top[c]) * (x + y) / (2 * SIZE - 2);
                    row[x * 3 + c] = (uint8_t)((p[c] * p[3] + back * (255 - p[3]) + 127) / 255);
                }
            }
            jpeg_write_scanlines(&info, rows, 1);
        }
        jpeg_finish_compress(&info);
        result = data;
    }
    jpeg_destroy_compress(&info);
    return result;
}

static int read_at(FILE *f, uint64_t at, void *to, size_t n)
{
    return fseek(f, (long)at, SEEK_SET) == 0 && fread(to, 1, n, f) == n;
}

static const char *set_icon(FILE *f, const unsigned char *jpeg, size_t length, uint64_t assets)
{
    if (fseek(f, 0, SEEK_END) != 0)
        return "can't find its end";
    long end = ftell(f);
    if (end < 0 || (uint64_t)end < assets + 56)
        return "can't find its end";
    if (fwrite(jpeg, 1, length, f) != length || fflush(f) != 0 || fsync(fileno(f)) != 0)
        return "can't write the icon";
    unsigned char *back = malloc(length);
    int same = back && read_at(f, (uint64_t)end, back, length) && memcmp(back, jpeg, length) == 0;
    free(back);
    if (!same)
        return "the icon didn't read back the same";
    uint64_t place[2] = {(uint64_t)end - assets, length};
    if (fseek(f, (long)(assets + 8), SEEK_SET) != 0 || fwrite(place, 1, sizeof place, f) != sizeof place || fflush(f) != 0 || fsync(fileno(f)) != 0)
        return "can't write the header";
    return NULL;
}

void first_start_icon(void)
{
    static const char *const places[] = {APP "App.icns", APP "Resources/App.icns", APP "Contents/Resources/App.icns", APP "MacOS/App.icns"};
    FILE *f = NULL;
    for (int i = 0; i < 4 && !f; i++)
        f = fopen(places[i], "rb");
    if (!f)
        return;
    static uint8_t icns[1 << 20];
    size_t length = fread(icns, 1, sizeof icns, f);
    fclose(f);

    // Offsets in the header are from its start: "ASET", version, then icon, nacp and romfs (offset, size).
    uint8_t start[32], head[56], first[96];
    uint32_t program;
    uint64_t icon[2];
    if (!(f = fopen(APP "stardew.nro", "rb")))
        return;
    int known = read_at(f, 0, start, sizeof start) && memcmp(start + 16, "NRO0", 4) == 0;
    memcpy(&program, start + 24, 4);
    known = known && read_at(f, program, head, sizeof head) && memcmp(head, "ASET", 4) == 0;
    memcpy(icon, head + 8, sizeof icon);
    int done = known && icon[1] >= sizeof first && read_at(f, program + icon[0], first, sizeof first);
    if (done) {
        done = 0;
        for (size_t i = 0; i + sizeof MARK - 1 <= sizeof first; i++)
            done |= memcmp(first + i, MARK, sizeof MARK - 1) == 0;
    }
    fclose(f);
    if (!known || done)
        return;

    uint8_t picture[32 * 32 * 4];
    unsigned long jpeg_length = 0;
    unsigned char *jpeg = read_icns(icns, length, picture) ? make_jpeg(picture, &jpeg_length) : NULL;
    if (!jpeg) {
        printf("icon: App.icns isn't as expected, so the icon stays as it is\n");
        return;
    }
    const char *why = "can't open it for writing";
    if ((f = fopen(APP "stardew.nro", "r+b"))) {
        why = set_icon(f, jpeg, jpeg_length, program);
        if (fclose(f) != 0 && !why)
            why = "can't close it";
    }
    free(jpeg);
    if (why)
        printf("icon: stardew.nro keeps its icon: %s\n", why);
    else
        printf("icon: stardew.nro now has the one from App.icns (%lu bytes)\n", jpeg_length);
}

#endif
