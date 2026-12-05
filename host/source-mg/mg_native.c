// SPDX-License-Identifier: MIT
//
// MonoGame's native library loading, on a console without dynamic libraries.
//
// MonoGame.Framework.DesktopGL 3.8.0.1641 does not P/Invoke SDL2 or OpenAL. Its FuncLoader
// dlopen()s "libSDL2-2.0.so.0" and "libopenal.so.1" (trying a few folders first) and dlsym()s
// each function, then makes a delegate from the pointer. Those dlopen/dlsym calls are
// P/Invokes into "libdl.so.2", so they reach the host's PINVOKE_OVERRIDE, which sends them here:
//
//   dlopen   returns a fake handle for any path naming SDL2 or OpenAL, and NULL otherwise;
//   dlsym    looks the name up in the statically linked SDL2 or OpenAL (mg_symbols.c);
//   uname    says "Linux": MonoGame's CurrentPlatform calls libc's uname to tell Linux from
//            macOS, and picks libdl's dlopen for Linux.
//
// OpenGL functions come from SDL_GL_GetProcAddress, which SDL answers with OunceVK's
// eglGetProcAddress. Every name we cannot resolve is logged. A few SDL functions are handed
// out wrapped (mg_sdl.c: GL context profile, controllers).

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "mg_native.h"

#define HANDLE_SDL ((void *)0x5d12)
#define HANDLE_OPENAL ((void *)0x0a1a)

static const char *g_last_error;

static int contains(const char *haystack, const char *needle)
{
    return haystack && strstr(haystack, needle) != NULL;
}

static void *mg_dlopen(const char *path, int flags)
{
    (void)flags;
    void *handle = NULL;
    if (contains(path, "SDL2"))
        handle = HANDLE_SDL;
    else if (contains(path, "openal") || contains(path, "soft_oal"))
        handle = HANDLE_OPENAL;
    // MonoGame tries the app folder and runtimes/linux-x64/native before the bare name, so
    // every path naming the library gets the handle; anything else is refused and logged.
    fprintf(stderr, "mg: dlopen(\"%s\") -> %s\n", path ? path : "(null)",
            handle == HANDLE_SDL ? "SDL2 (static)" : handle == HANDLE_OPENAL ? "OpenAL Soft (static)" : "NULL");
    g_last_error = handle ? NULL : "mg: no such library on Switch 2";
    return handle;
}

static void *lookup(const MgSymbol *table, const char *name)
{
    for (; table->name; table++)
        if (strcmp(table->name, name) == 0)
            return table->address;
    return NULL;
}

static void *mg_dlsym(void *handle, const char *name)
{
    void *address = NULL;
    if (handle == HANDLE_SDL && name && (address = lookup(mg_sdl_wrappers, name)) != NULL)
        return address;
    if (handle == HANDLE_SDL)
        address = lookup(mg_sdl_symbols, name);
    else if (handle == HANDLE_OPENAL)
        address = lookup(mg_openal_symbols, name);
    if (!address) {
        fprintf(stderr, "mg: DLSYM MISSING: %s (handle %p)\n", name ? name : "(null)", handle);
        g_last_error = "mg: symbol not found";
    }
    return address;
}

static char *mg_dlerror(void)
{
    const char *error = g_last_error;
    g_last_error = NULL;
    return (char *)error;
}

static int mg_dlclose(void *handle)
{
    (void)handle;
    return 0;
}

// MonoGame reads only the first field (sysname) as a C string from an 8 KiB buffer.
static int mg_uname(char *buffer)
{
    static const char fields[][65] = {"Linux", "switch2", "6.0.0-switch2", "#1", "aarch64"};
    memset(buffer, 0, sizeof(fields) + 65);
    memcpy(buffer, fields, sizeof(fields));
    return 0;
}

void *sv_resolve(const char *library_name, const char *entrypoint_name);

void *mg_resolve(const char *library_name, const char *entrypoint_name)
{
    void *game = sv_resolve(library_name, entrypoint_name);
    if (game)
        return game;
    // libdl on Linux; MonoGame's macOS branch takes the same functions from libSystem.dylib.
    if (contains(library_name, "libdl") || contains(library_name, "libSystem.dylib")) {
        if (strcmp(entrypoint_name, "dlopen") == 0)
            return (void *)mg_dlopen;
        if (strcmp(entrypoint_name, "dlsym") == 0)
            return (void *)mg_dlsym;
        if (strcmp(entrypoint_name, "dlerror") == 0)
            return (void *)mg_dlerror;
        if (strcmp(entrypoint_name, "dlclose") == 0)
            return (void *)mg_dlclose;
        return NULL;
    }
    if (strcmp(library_name, "libc") == 0 && strcmp(entrypoint_name, "uname") == 0)
        return (void *)mg_uname;
    return NULL;
}
