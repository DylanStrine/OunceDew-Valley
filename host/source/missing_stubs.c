// SPDX-License-Identifier: MIT
//
// Stand-ins for P/Invokes nobody resolves. If PINVOKE_OVERRIDE returns NULL, CoreCLR falls back
// to loading the library itself, which on this console ended the process with no message
// (seen for SystemNative_ChDir and libobjc). Instead, main.cpp hands out one of these: each
// remembers its name, logs "MISSING CALLED: library!name" when called, and returns -1 with
// errno ENOSYS (System.Native's failure convention; 0xffffffff... elsewhere), so the managed
// side gets an error it can report.

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define SLOTS 128
static char g_names[SLOTS][128];
static int g_used;

static int64_t missing_called(int slot)
{
    fprintf(stderr, "MISSING CALLED: %s (returning -1)\n", g_names[slot]);
    errno = ENOSYS;
    return -1;
}

#define STUB(n) static int64_t stub_##n(void) { return missing_called(n); }
#define STUB8(n) STUB(n##0) STUB(n##1) STUB(n##2) STUB(n##3) STUB(n##4) STUB(n##5) STUB(n##6) STUB(n##7)
STUB8(0) STUB8(1) STUB8(2) STUB8(3) STUB8(4) STUB8(5) STUB8(6) STUB8(7)
STUB8(8) STUB8(9) STUB8(10) STUB8(11) STUB8(12) STUB8(13) STUB8(14) STUB8(15)
#define REF8(n) stub_##n##0, stub_##n##1, stub_##n##2, stub_##n##3, stub_##n##4, stub_##n##5, stub_##n##6, stub_##n##7
static int64_t (*const g_stubs[SLOTS])(void) = {
    REF8(0), REF8(1), REF8(2), REF8(3), REF8(4), REF8(5), REF8(6), REF8(7),
    REF8(8), REF8(9), REF8(10), REF8(11), REF8(12), REF8(13), REF8(14), REF8(15),
};

void *hello_missing_stub(const char *library_name, const char *entrypoint_name)
{
    char name[128];
    snprintf(name, sizeof(name), "%s!%s", library_name, entrypoint_name);
    for (int i = 0; i < g_used; i++)
        if (strcmp(g_names[i], name) == 0)
            return (void *)g_stubs[i];
    if (g_used == SLOTS)
        return NULL;
    memcpy(g_names[g_used], name, sizeof(name));
    return (void *)g_stubs[g_used++];
}
