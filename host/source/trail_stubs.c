// SPDX-License-Identifier: MIT
//
// The STS2 CoreCLR fork calls these "crash trail" hooks, which the STS2 port
// implements in its Godot platform code (platform/switch2/crash_trail.c, backed
// by the kaihen-memkeeper plugin). dotnet-hello has no crash trail, so most do
// nothing. The JIT hooks log to stderr (native.log): every compile while CoreCLR
// tracing is on (HelloNative.set_trace, see hello_native.c), and a failed compile
// always.

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

int hello_trace_enabled(void);

static __thread char g_jit_type[96];
static __thread char g_jit_method[96];
static __thread uint32_t g_jit_tier;

// A short tag for the calling thread: Horizon keeps each thread's TLS address in TPIDRRO_EL0.
static unsigned thread_tag(void)
{
    uint64_t tls;
    __asm__ __volatile__("mrs %0, tpidrro_el0" : "=r"(tls));
    return (unsigned)((tls >> 9) & 0xffff);
}

void switch2_trail_open(void) {}
void switch2_trail_close(void) {}
int switch2_trail_active(void) { return 0; }
uint32_t switch2_trail_intern(const char *text, size_t length) { (void)text; (void)length; return 0; }
uint32_t switch2_trail_enter(uint32_t kind, uint32_t name) { (void)kind; (void)name; return 0; }
void switch2_trail_leave(uint32_t token) { (void)token; }
void switch2_trail_frame(void) {}
void switch2_trail_note(const char *text) { if (text) fprintf(stderr, "TRAIL NOTE: %s\n", text); }

void switch2_trail_jit_begin(const char *type_name, const char *method_name, uint32_t tier)
{
    snprintf(g_jit_type, sizeof(g_jit_type), "%s", type_name ? type_name : "?");
    snprintf(g_jit_method, sizeof(g_jit_method), "%s", method_name ? method_name : "?");
    g_jit_tier = tier;
    if (hello_trace_enabled())
        fprintf(stderr, "[%04x] JIT begin %s::%s tier %u\n", thread_tag(), g_jit_type, g_jit_method, tier);
}

void switch2_trail_jit_end(int failed)
{
    if (failed)
        fprintf(stderr, "[%04x] JIT FAILED %s::%s tier %u\n", thread_tag(), g_jit_type, g_jit_method, g_jit_tier);
    else if (hello_trace_enabled())
        fprintf(stderr, "[%04x] JIT end %s::%s\n", thread_tag(), g_jit_type, g_jit_method);
}

void switch2_trail_suspend(uint32_t reason, int for_gc) { (void)reason; (void)for_gc; }
void switch2_trail_gc_done(int generation) { (void)generation; }
void switch2_trail_resume(void) {}
void switch2_trail_fatal(uint32_t code, uint64_t address, const char *text)
{
    fprintf(stderr, "TRAIL FATAL: code 0x%x address 0x%llx %s\n", code, (unsigned long long)address, text ? text : "");
}
