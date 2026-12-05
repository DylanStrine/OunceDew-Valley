// SPDX-License-Identifier: MIT
//
// Leaving the game cleanly, back to hbmenu.
//
// Stardew's Exit to Desktop ends in Environment.Exit (SMAPI calls it when the game closes), and the
// runtime then calls exit() on its own thread. libnx's exit is only safe on the main thread: it
// returns to hbloader on the main thread's saved stack, so from any other thread the process dies.
// (The threadCreate wrapper also spreads new threads over the cores; see below.)
// The host links with --wrap=exit/_exit/threadCreate (see ../Makefile): exit on another thread
// tells the main thread, which pauses every thread the runtime made (none may run once libnx tears
// the services down and hbloader reuses the memory) and returns from main as usual.

#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <switch.h>

void __real_exit(int code) __attribute__((noreturn));
void __real__exit(int code) __attribute__((noreturn));
Result __real_threadCreate(Thread *t, ThreadFunc entry, void *arg, void *stack_mem, size_t stack_sz, int prio, int cpuid);

#define MAX_THREADS 512
static Handle g_threads[MAX_THREADS];
static int g_thread_count;
static Mutex g_lock;
static Handle g_main;
static UEvent g_exit_event;
static int g_ready;
static volatile int g_exit_code;

// Cores. A thread made with the default core (-2, which every pthread is) is tied to the
// process's one default core, so the runtime's threads (JIT, GC, thread pool, the game's loading
// tasks) all shared a single core. Give each new thread every core the process may use, with ideal
// cores in turn, so the kernel spreads them out.
static u64 g_core_mask;
static int g_cores[64], g_core_count, g_next_core, g_spread;

int switch2host_core_count(void)
{
    if (!g_core_mask) {
        u64 mask = 0;
        if (R_FAILED(svcGetInfo(&mask, InfoType_CoreMask, CUR_PROCESS_HANDLE, 0)) || !mask)
            mask = 1;
        for (int c = 0; c < 64; c++)
            if (mask & (1ULL << c))
                g_cores[g_core_count++] = c;
        g_core_mask = mask;
    }
    return g_core_count;
}

Result __wrap_threadCreate(Thread *t, ThreadFunc entry, void *arg, void *stack_mem, size_t stack_sz, int prio, int cpuid)
{
    Result rc = __real_threadCreate(t, entry, arg, stack_mem, stack_sz, prio, cpuid);
    if (R_SUCCEEDED(rc) && t && cpuid == -2 && switch2host_core_count() > 1) {
        mutexLock(&g_lock);
        int ideal = g_cores[g_next_core++ % g_core_count];
        mutexUnlock(&g_lock);
        if (R_SUCCEEDED(svcSetThreadCoreMask(t->handle, ideal, g_core_mask)))
            __atomic_fetch_add(&g_spread, 1, __ATOMIC_RELAXED);
    }
    if (R_SUCCEEDED(rc) && t) {
        mutexLock(&g_lock);
        // reuse the slot of a handle that's gone (closed handles fail svcGetThreadId)
        int slot = -1;
        for (int i = 0; i < g_thread_count && slot < 0; i++) {
            u64 id;
            if (g_threads[i] == t->handle || R_FAILED(svcGetThreadId(&id, g_threads[i])))
                slot = i;
        }
        if (slot < 0 && g_thread_count < MAX_THREADS)
            slot = g_thread_count++;
        if (slot >= 0)
            g_threads[slot] = t->handle;
        mutexUnlock(&g_lock);
    }
    return rc;
}

int switch2host_threads_spread(void) { return g_spread; }

void exit_hook_init(void)
{
    g_main = threadGetCurHandle();
    ueventCreate(&g_exit_event, false);
    g_ready = 1;
}

Waiter exit_hook_waiter(void) { return waiterForUEvent(&g_exit_event); }
int exit_hook_code(void) { return g_exit_code; }

static void __attribute__((noreturn)) park(int code, const char *how)
{
    g_exit_code = code;
    fprintf(stderr, "%s(%d) on a runtime thread: handing the exit to the main thread\n", how, code);
    fflush(NULL);
    ueventSignal(&g_exit_event);
    for (;;)
        svcSleepThread(INT64_MAX);
}

void __wrap_exit(int code)
{
    if (!g_ready || threadGetCurHandle() == g_main)
        __real_exit(code);
    park(code, "exit");
}

void __wrap__exit(int code)
{
    if (!g_ready || threadGetCurHandle() == g_main)
        __real__exit(code);
    park(code, "_exit");
}

// From the main thread, just before it returns to hbloader.
void exit_hook_pause_threads(void)
{
    Handle self = threadGetCurHandle();
    int paused = 0;
    mutexLock(&g_lock);
    for (int i = 0; i < g_thread_count; i++)
        if (g_threads[i] != self && R_SUCCEEDED(svcSetThreadActivity(g_threads[i], ThreadActivity_Paused)))
            paused++;
    mutexUnlock(&g_lock);
    // no stdio here: a paused thread may hold its lock
    char line[64];
    snprintf(line, sizeof line, "paused %d runtime thread(s)\n", paused);
    write(STDERR_FILENO, line, strlen(line));
}
