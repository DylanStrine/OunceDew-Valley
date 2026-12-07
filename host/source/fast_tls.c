// SPDX-License-Identifier: MIT
//
// The runtime keeps its data for each thread in switch2_coreclr_tls_slot (STS2 port, coreclr_compat.c).
// It's asked for whenever an object is made, a thread static is used or the runtime needs to know which
// thread it's on: many millions of times while mods load. It starts with pthread_once, and this C library's
// pthread_once takes one lock for the whole process every time, also long after the first. So all threads
// stood in line for it: with code being compiled on the spare cores, the main thread spent about 85% of
// Content Patcher's loading waiting for that lock.
//
// This does the same without the lock. The linker sends the calls here (--wrap, host/Makefile).

#include <switch.h>

void **__real_switch2_coreclr_tls_slot(int slot);
unsigned int switch2_coreclr_tls_initialize(void); // makes the thread key if needed; always gives the same one

static u32 g_key; // the thread key plus 1, 0 until it's known

void **__wrap_switch2_coreclr_tls_slot(int slot)
{
    u32 key = __atomic_load_n(&g_key, __ATOMIC_ACQUIRE);
    if (__builtin_expect(key != 0, 1)) {
        void **slots = threadTlsGet((s32)(key - 1));
        if (__builtin_expect(slots != NULL, 1))
            return &slots[slot];
    } else {
        __atomic_store_n(&g_key, switch2_coreclr_tls_initialize() + 1, __ATOMIC_RELEASE);
    }
    return __real_switch2_coreclr_tls_slot(slot); // the first time on this thread
}
