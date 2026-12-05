// SPDX-License-Identifier: MIT
//
// "HelloNative": diagnostics the managed tests call through P/Invoke (resolved by
// hello_extra_resolve in system_native_extra.c).
//
//   set_trace(int on)            Turns the STS2 fork's CoreCLR tracing on or off. The fork
//                                sends every fprintf in CoreCLR (its own Switch 2 JIT
//                                messages included, such as a failed jitCreate) through
//                                switch2_coreclr_trace, which prints only while this is on.
//                                The JIT trail hooks in trail_stubs.c follow it too.
//   jit_stats(u64 *out, int n)   The fork's kaiHEN JIT mapping counters (switch2_jit_stats in
//                                runtime/switch2/coreclr_doublemapping.cpp): tick frequency,
//                                then count/ticks/bytes/largest for publish, map, create and
//                                close, then the number of live mappings.

#include <stdint.h>

void switch2_coreclr_set_trace(int enabled);
int switch2_jit_stats(uint64_t *out, int count);

static volatile int g_trace;

int hello_trace_enabled(void)
{
    return g_trace;
}

void hello_native_set_trace(int32_t enabled)
{
    g_trace = enabled != 0;
    switch2_coreclr_set_trace(g_trace);
}

int32_t hello_native_jit_stats(uint64_t *out, int32_t count)
{
    return switch2_jit_stats(out, count);
}
