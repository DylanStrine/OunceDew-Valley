// SPDX-License-Identifier: MIT
//
// "Switch2Host": writes into code the runtime already published, for Harmony (SMAPI's mods
// patch game methods by writing a jump at the start of their compiled code).
//
// Code on the Switch 2 is RX only. kaiHEN gives each JIT mapping a separate RW staging buffer
// (jitGetRwAddr; for CoreCLR's mappings switch2_get_jit_rw_address finds it) whose bytes reach
// the RX copy only when published. So a write here:
//   1. finds the CoreCLR JIT mapping that holds the target (switch2_query_jit_mapping);
//   2. copies the bytes into its staging buffer too, so a later publish by CoreCLR of the same
//      range carries them rather than undoing them;
//   3. publishes just these bytes through kaiHEN's RO alias (kaihenPublishJitAlias, which
//      needs only the mapping's RX base), and invalidates the instruction cache for them.
// Code outside the JIT mappings (ReadyToRun code in the framework's images) cannot be changed:
// the call fails, and the managed side reports it to Harmony as an error.

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <switch.h>
#include <kaihen.h>

// From the STS2 runtime (runtime/switch2/coreclr_doublemapping.cpp).
int switch2_query_jit_mapping(const void *address, void **base, size_t *length);
void *switch2_get_jit_rw_address(const void *address);

static Mutex g_patch_lock;

// 0 on success; -1: not in a JIT mapping; -2: no staging address; -3: publish failed.
int32_t switch2host_code_write(void *destination, const void *source, size_t size)
{
    void *base = NULL;
    size_t length = 0;
    if (!size)
        return 0;
    if (!switch2_query_jit_mapping(destination, &base, &length) ||
        (uint8_t *)destination + size > (uint8_t *)base + length) {
        fprintf(stderr, "Switch2Host: %p (+%zu) is not in a JIT mapping; cannot patch it\n", destination, size);
        return -1;
    }
    void *staging = switch2_get_jit_rw_address(destination);
    if (!staging)
        return -2;

    static int traced;
    if (traced++ < 40)
        fprintf(stderr, "Switch2Host: write %zu at %p (mapping %p+0x%zx, staging %p)\n", size, destination, base, length, staging);
    mutexLock(&g_patch_lock);
    memcpy(staging, source, size);
    Jit jit;
    memset(&jit, 0, sizeof jit);
    jit.rx_addr = base;
    jit.size = length;
    Result rc = kaihenPublishJitAlias(&jit, (size_t)((uint8_t *)destination - (uint8_t *)base), source, size);
    if (R_SUCCEEDED(rc))
        armICacheInvalidate(destination, size);
    mutexUnlock(&g_patch_lock);

    if (traced <= 40)
        fprintf(stderr, "Switch2Host: published, rc 0x%x\n", rc);
    if (R_FAILED(rc)) {
        fprintf(stderr, "Switch2Host: publish of %zu bytes at %p failed: 0x%x\n", size, destination, rc);
        return -3;
    }
    return 0;
}

// 1 if the address is in a JIT mapping (so switch2host_code_write can change it).
int32_t switch2host_code_is_writable(const void *address)
{
    void *base;
    size_t length;
    return switch2_query_jit_mapping(address, &base, &length) ? 1 : 0;
}

// Moves the calling thread to one CPU core (one the process may use; see core_count), so long
// background work (SwitchTweaks precompiling game code) runs on a core of its own. Returns the
// svcSetThreadCoreMask result (0 on success).
int32_t switch2host_thread_set_core(int32_t core)
{
    Result rc = svcSetThreadCoreMask(CUR_THREAD_HANDLE, core, 1u << core);
    u64 current = 0;
    svcGetInfo(&current, InfoType_CoreMask, CUR_PROCESS_HANDLE, 0);
    fprintf(stderr, "Switch2Host: thread to core %d: rc 0x%x (process core mask 0x%llx, now on core %d)\n",
            core, rc, (unsigned long long)current, svcGetCurrentProcessorNumber());
    return (int32_t)rc;
}

int switch2host_core_count(void);     // exit_hook.c
int switch2host_threads_spread(void);

// CPU boost (ApmCpuBoostMode_FastLoad: faster CPU, slower GPU) while loading; 0 turns it off.
// main turns it on at launch; SwitchTweaks turns it off at the title screen, and on again while a
// save loads. Returns the result (0 on success).
int32_t switch2host_cpu_boost(int32_t on)
{
    Result rc = appletSetCpuBoostMode(on ? ApmCpuBoostMode_FastLoad : ApmCpuBoostMode_Normal);
    fprintf(stderr, "Switch2Host: CPU boost %s: rc 0x%x\n", on ? "on" : "off", rc);
    return (int32_t)rc;
}

// The cores the process may use, as a bit mask (bit n: core n).
static int64_t switch2host_core_mask(void)
{
    u64 mask = 0;
    svcGetInfo(&mask, InfoType_CoreMask, CUR_PROCESS_HANDLE, 0);
    return (int64_t)mask;
}

// Milliseconds since the host started (main calls switch2host_mark_start first thing), so the
// host, the launcher, SMAPI and SwitchTweaks log boot stages on one clock.
static u64 g_start_tick;

void switch2host_mark_start(void)
{
    if (!g_start_tick)
        g_start_tick = armGetSystemTick();
}

int64_t switch2host_uptime_ms(void)
{
    switch2host_mark_start();
    return (int64_t)(armTicksToNs(armGetSystemTick() - g_start_tick) / 1000000);
}

// The process's memory as the kernel accounts it: the total it may use, and what is in use now.
int64_t switch2host_memory_total(void)
{
    u64 value = 0;
    svcGetInfo(&value, InfoType_TotalMemorySize, CUR_PROCESS_HANDLE, 0);
    return (int64_t)value;
}

int64_t switch2host_memory_used(void)
{
    u64 value = 0;
    svcGetInfo(&value, InfoType_UsedMemorySize, CUR_PROCESS_HANDLE, 0);
    return (int64_t)value;
}

int switch2host_png_info(const uint8_t *data, int length, int *width, int *height);
int switch2host_png_decode(const uint8_t *data, int length, uint8_t *pixels, int64_t pixels_length);
const char *switch2host_png_error(void);

#ifdef HOST_APP_STARDEW
// source-mg/profiler.c
int32_t switch2host_profile_start(void);
int32_t switch2host_profile_take(uint64_t *out, int32_t max_samples);
void *switch2host_profile_method(uint64_t pc);
int32_t switch2host_profile_is_dynamic(void *method);
const char *switch2host_profile_name(void *method);
int64_t switch2host_profile_offset(uint64_t pc);
// stat_cache.c
void switch2host_stat_cache_counts(uint64_t *out);
void switch2host_read_ahead_end(int64_t *out);
int64_t switch2host_ask_about_mods(void);
// mg_sdl.c
void switch2host_set_4k(int on);
// hires.c
void switch2host_next_texture_size(int w, int h);
// boot_progress.c
void switch2host_boot_progress(int stage, int done, int total);
// big_alloc.c
void switch2host_memory_state(int64_t *out);
// lzx.c
int32_t switch2host_lzx_unpack(const uint8_t *in, int32_t in_len, uint8_t *out, int32_t out_len);
#endif

void *switch2host_resolve(const char *entrypoint_name)
{
#ifdef HOST_APP_STARDEW
    if (strcmp(entrypoint_name, "profile_start") == 0)
        return (void *)switch2host_profile_start;
    if (strcmp(entrypoint_name, "profile_take") == 0)
        return (void *)switch2host_profile_take;
    if (strcmp(entrypoint_name, "profile_method") == 0)
        return (void *)switch2host_profile_method;
    if (strcmp(entrypoint_name, "profile_is_dynamic") == 0)
        return (void *)switch2host_profile_is_dynamic;
    if (strcmp(entrypoint_name, "profile_name") == 0)
        return (void *)switch2host_profile_name;
    if (strcmp(entrypoint_name, "profile_offset") == 0)
        return (void *)switch2host_profile_offset;
    if (strcmp(entrypoint_name, "stat_cache_counts") == 0)
        return (void *)switch2host_stat_cache_counts;
    if (strcmp(entrypoint_name, "read_ahead_end") == 0)
        return (void *)switch2host_read_ahead_end;
    if (strcmp(entrypoint_name, "ask_about_mods") == 0)
        return (void *)switch2host_ask_about_mods;
    if (strcmp(entrypoint_name, "set_4k") == 0)
        return (void *)switch2host_set_4k;
    if (strcmp(entrypoint_name, "next_texture_size") == 0)
        return (void *)switch2host_next_texture_size;
    if (strcmp(entrypoint_name, "boot_progress") == 0)
        return (void *)switch2host_boot_progress;
    if (strcmp(entrypoint_name, "memory_state") == 0)
        return (void *)switch2host_memory_state;
    if (strcmp(entrypoint_name, "lzx_unpack") == 0)
        return (void *)switch2host_lzx_unpack;
#endif
    if (strcmp(entrypoint_name, "png_info") == 0)
        return (void *)switch2host_png_info;
    if (strcmp(entrypoint_name, "png_decode") == 0)
        return (void *)switch2host_png_decode;
    if (strcmp(entrypoint_name, "png_error") == 0)
        return (void *)switch2host_png_error;
    if (strcmp(entrypoint_name, "memory_total") == 0)
        return (void *)switch2host_memory_total;
    if (strcmp(entrypoint_name, "memory_used") == 0)
        return (void *)switch2host_memory_used;
    if (strcmp(entrypoint_name, "uptime_ms") == 0)
        return (void *)switch2host_uptime_ms;
    if (strcmp(entrypoint_name, "cpu_boost") == 0)
        return (void *)switch2host_cpu_boost;
    if (strcmp(entrypoint_name, "core_mask") == 0)
        return (void *)switch2host_core_mask;
    if (strcmp(entrypoint_name, "threads_spread") == 0)
        return (void *)switch2host_threads_spread;
    if (strcmp(entrypoint_name, "thread_set_core") == 0)
        return (void *)switch2host_thread_set_core;
    if (strcmp(entrypoint_name, "code_write") == 0)
        return (void *)switch2host_code_write;
    if (strcmp(entrypoint_name, "code_is_writable") == 0)
        return (void *)switch2host_code_is_writable;
    return NULL;
}
