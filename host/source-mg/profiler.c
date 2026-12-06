// SPDX-License-Identifier: MIT
//
// A sampling profiler for the game's main thread, off unless SwitchTweaks starts it (profile.txt). A
// host thread pauses the main thread every few ms, notes where it is and follows the frame pointers up
// its stack, and lets it go on. SwitchTweaks (Profiler.cs) collects the samples, asks here which .NET
// method each address belongs to, and writes the result to SMAPI's log.

#ifdef HOST_APP_STARDEW

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <switch.h>

#define DEPTH 64
#define MAX_SAMPLES 7000
#define INTERVAL_NS 2500000

// CoreCLR (vm/codeman.cpp, vm/method.cpp), linked in statically.
extern void *_ZN16ExecutionManager17GetCodeMethodDescEm(u64 pc);
extern const char *_ZN10MethodDesc7GetNameEv(void *method);
extern char _start[]; // the start of this program (at 0 in stardew.elf), to turn addresses into offsets

static Thread g_sampler, *g_target;
static Mutex g_samples_lock; // never taken while the main thread is paused
static u64 (*g_samples)[DEPTH];
static int g_count;

static void sample(u64 *out)
{
    memset(out, 0, DEPTH * sizeof *out);
    if (R_FAILED(threadPause(g_target)))
        return;
    ThreadContext context;
    if (R_SUCCEEDED(svcGetThreadContext3(&context, g_target->handle))) {
        u64 low = (u64)g_target->stack_mirror, high = low + g_target->stack_sz;
        int n = 0;
        out[n++] = context.pc.x;
        u64 fp = context.fp;
        while (n < DEPTH && fp >= low && fp + 16 <= high && !(fp & 7)) {
            u64 next = ((u64 *)fp)[0], lr = ((u64 *)fp)[1];
            if (!lr)
                break;
            out[n++] = lr - 4; // the call, not the instruction after it
            if (next <= fp)
                break;
            fp = next;
        }
    }
    threadResume(g_target);
}

static void sampler(void *unused)
{
    (void)unused;
    u64 one[DEPTH];
    for (;;) {
        svcSleepThread(INTERVAL_NS);
        sample(one);
        if (!one[0])
            continue;
        mutexLock(&g_samples_lock);
        if (g_count < MAX_SAMPLES)
            memcpy(g_samples[g_count++], one, sizeof one);
        mutexUnlock(&g_samples_lock);
    }
}

// Starts sampling the calling thread. 0 on success.
int32_t switch2host_profile_start(void)
{
    if (g_target)
        return 0;
    Thread *self = threadGetSelf();
    if (!self || !self->stack_mirror)
        return -1;
    g_samples = malloc(sizeof *g_samples * MAX_SAMPLES);
    if (!g_samples)
        return -2;
    g_target = self;
    Result rc = threadCreate(&g_sampler, sampler, NULL, NULL, 0x8000, 0x2b, -2);
    if (R_SUCCEEDED(rc))
        rc = threadStart(&g_sampler);
    fprintf(stderr, "profiler: started, rc 0x%x\n", rc);
    return (int32_t)rc;
}

// Copies the samples so far (DEPTH addresses each, innermost first, 0 at the end) and starts again.
int32_t switch2host_profile_take(u64 *out, int32_t max_samples)
{
    if (!g_samples)
        return 0;
    mutexLock(&g_samples_lock);
    int n = g_count < max_samples ? g_count : max_samples;
    memcpy(out, g_samples, sizeof *g_samples * n);
    g_count = 0;
    mutexUnlock(&g_samples_lock);
    return n;
}

// The .NET method (MethodDesc) at an address, or NULL for native code.
void *switch2host_profile_method(u64 pc)
{
    return _ZN16ExecutionManager17GetCodeMethodDescEm(pc);
}

// Whether it's a method made at run time (Harmony's, stubs), which reflection can't look up:
// MethodDesc::m_wFlags, classification mcDynamic (vm/method.hpp).
int32_t switch2host_profile_is_dynamic(void *method)
{
    return (((u16 *)method)[3] & 7) == 7;
}

const char *switch2host_profile_name(void *method)
{
    return _ZN10MethodDesc7GetNameEv(method);
}

// An address in this program as an offset in stardew.elf.
int64_t switch2host_profile_offset(u64 pc)
{
    return (int64_t)(pc - (u64)_start);
}

#endif
