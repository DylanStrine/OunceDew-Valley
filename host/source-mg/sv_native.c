// SPDX-License-Identifier: MIT
//
// Native libraries Stardew Valley 1.6 P/Invokes directly (besides SDL2 and OpenAL, which its
// MonoGame loads through mg_native.c):
//
//   libSDL2-2.0.0.dylib   SDL_GetClipboardText (its macOS clipboard class): the static SDL.
//   liblwjgl_lz4          LWJGL's LZ4 JNI exports, called with two dummy JNIEnv/jclass
//                         arguments first: devkitPro's liblz4.
//   steam_api, sdkencryptedappticket, GalaxyCSharpGlue
//                         Steamworks.NET and GOG Galaxy. There is no Steam on the console: the
//                         init calls report failure (SteamAPI_Init false, SteamAPI_InitFlat
//                         "failed"), so the game runs as when Steam is not running, and every
//                         other call returns 0. Each name is logged the first time.

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <lz4.h>
#include "mg_native.h"

static int sv_lz4_compress_bound(void *env, void *cls, int input_size)
{
    (void)env, (void)cls;
    return LZ4_compressBound(input_size);
}

static int sv_lz4_compress_default(void *env, void *cls, const char *source, char *destination, int source_size, int capacity)
{
    (void)env, (void)cls;
    return LZ4_compress_default(source, destination, source_size, capacity);
}

static int sv_lz4_decompress_safe(void *env, void *cls, const char *source, char *destination, int compressed_size, int capacity)
{
    (void)env, (void)cls;
    return LZ4_decompress_safe(source, destination, compressed_size, capacity);
}

static const MgSymbol lz4_symbols[] = {
    {"Java_org_lwjgl_util_lz4_LZ4_LZ4_1compressBound", (void *)sv_lz4_compress_bound},
    {"Java_org_lwjgl_util_lz4_LZ4_nLZ4_1compress_1default", (void *)sv_lz4_compress_default},
    {"Java_org_lwjgl_util_lz4_LZ4_nLZ4_1decompress_1safe", (void *)sv_lz4_decompress_safe},
    {0, 0},
};

static uint64_t sv_zero(void)
{
    return 0;
}

// ESteamAPIInitResult: 0 OK, 1 FailedGeneric, 2 NoSteamClient. (The error message buffer is
// left alone: its position differs between SteamAPI_InitFlat and SteamInternal_SteamAPI_Init.)
static int sv_steam_init_failed(void)
{
    return 2;
}

static void *lookup(const MgSymbol *table, const char *name)
{
    for (; table->name; table++)
        if (strcmp(table->name, name) == 0)
            return table->address;
    return NULL;
}

void *sv_resolve(const char *library_name, const char *entrypoint_name)
{
    if (strstr(library_name, "SDL2")) {
        void *address = lookup(mg_sdl_wrappers, entrypoint_name);
        return address ? address : lookup(mg_sdl_symbols, entrypoint_name);
    }
    if (strstr(library_name, "lwjgl_lz4"))
        return lookup(lz4_symbols, entrypoint_name);
    if (strstr(library_name, "steam_api") || strstr(library_name, "sdkencryptedappticket") || strstr(library_name, "GalaxyCSharpGlue")) {
        fprintf(stderr, "sv: %s!%s -> stub\n", library_name, entrypoint_name);
        if (strcmp(entrypoint_name, "SteamAPI_InitFlat") == 0 || strcmp(entrypoint_name, "SteamInternal_SteamAPI_Init") == 0)
            return (void *)sv_steam_init_failed;
        return (void *)sv_zero; // SteamAPI_Init and RestartAppIfNecessary: false; everything else 0
    }
    return NULL;
}
