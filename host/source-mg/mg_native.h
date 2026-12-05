// SPDX-License-Identifier: MIT
#pragma once

typedef struct {
    const char *name;
    void *address;
} MgSymbol;

extern const MgSymbol mg_sdl_symbols[];
extern const MgSymbol mg_openal_symbols[];
// SDL functions MonoGame gets wrapped (mg_sdl.c).
extern const MgSymbol mg_sdl_wrappers[];

// The app's folder on the SD card ("sdmc:/switch/dotnet-monogame"), for settings files.
void mg_set_app_dir(const char *directory);

// P/Invoke resolver for MonoGame's native loading (see mg_native.c). NULL if not ours.
void *mg_resolve(const char *library_name, const char *entrypoint_name);
