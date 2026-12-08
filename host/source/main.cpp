// SPDX-License-Identifier: MIT
//
// dotnet-hello: the smallest possible CoreCLR host for Switch 2 homebrew.
//
// It reuses the CoreCLR port from ounce-the-spire-2 (asuasu/dotnet-runtime-ounce,
// .NET 9.0.7) and its System.Native shim, but none of Godot. It starts the runtime,
// calls HelloSwitch2.Program.Run (an [UnmanagedCallersOnly] method) and exits.
//
// Layout on the SD card:
//   sdmc:/switch/dotnet-hello/dotnet-hello.nro
//   sdmc:/switch/dotnet-hello/runtime/*.dll   (Microsoft.NETCore.App 9.0.7, osx-arm64 pack)
//   sdmc:/switch/dotnet-hello/HelloSwitch2.dll
// Logs:
//   sdmc:/switch/dotnet-hello/native.log      (this host; stdout and stderr)
//   sdmc:/switch/dotnet-hello/hello.log       (the managed tests)

// Two spellings of the same folder:
// - Managed code sees a rooted Unix path. .NET's Path.GetFullPath on Unix only accepts paths
//   starting with '/' (it threw IndexOutOfRangeException on "sdmc:/..."), and the System.Native
//   shim returns SWITCH2_WORKING_DIRECTORY from GetCwd. libounce maps "/..." to the SD card.
// - CoreCLR's native side (TPA list, exe path) keeps the device path: coreclr_initialize
//   failed with E_ACCESSDENIED on "/switch/..." but worked with "sdmc:/switch/...".
//
// The same host also builds dotnet-monogame (make host APP=monogame, HOST_APP_MONOGAME): the
// MonoGame stage-2 test, HelloMonoGame.dll in sdmc:/switch/dotnet-monogame, with SDL2, OpenAL
// Soft and OunceVK's GL linked in (see ../source-mg).
// And stardew (make host APP=stardew, HOST_APP_STARDEW as well): stage 3, Stardew Valley itself,
// started by our StardewLauncher.dll from the game's files in sdmc:/switch/stardew.
#if defined(HOST_APP_STARDEW)
#define HOST_APP_NAME "stardew"
#define HOST_ASSEMBLY "StardewLauncher"
#define HOST_PROGRAM_TYPE "StardewLauncher.Program"
#elif defined(HOST_APP_MONOGAME)
#define HOST_APP_NAME "dotnet-monogame"
#define HOST_ASSEMBLY "HelloMonoGame"
#define HOST_PROGRAM_TYPE "HelloMonoGame.Program"
#else
#define HOST_APP_NAME "dotnet-hello"
#define HOST_ASSEMBLY "HelloSwitch2"
#define HOST_PROGRAM_TYPE "HelloSwitch2.Program"
#endif
#define SWITCH2_WORKING_DIRECTORY "/switch/" HOST_APP_NAME
#define SDMC_APP_DIR "sdmc:/switch/" HOST_APP_NAME

#include <dirent.h>
#include <malloc.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <string>
#include <switch.h>

// From ounce-the-spire-2: maps P/Invokes into System.Native and friends onto
// statically linked code. Defines switch2_system_native_resolve().
#include "system_native_shim.h"

#define APP_DIR SDMC_APP_DIR
#define RUNTIME_DIR APP_DIR "/runtime"
#define MAIN_ASSEMBLY APP_DIR "/" HOST_ASSEMBLY ".dll"

extern "C" int coreclr_initialize(const char *exePath, const char *appDomainFriendlyName,
                                  int propertyCount, const char **propertyKeys,
                                  const char **propertyValues, void **hostHandle,
                                  unsigned int *domainId);
extern "C" int coreclr_create_delegate(void *hostHandle, unsigned int domainId,
                                       const char *entryPointAssemblyName,
                                       const char *entryPointTypeName,
                                       const char *entryPointMethodName, void **delegate);
extern "C" void exit_hook_init(void);
extern "C" int switch2host_core_count(void);
extern "C" int32_t switch2host_cpu_boost(int32_t on);
extern "C" void switch2host_mark_start(void);
extern "C" int64_t switch2host_uptime_ms(void);
extern "C" int64_t switch2host_memory_total(void);
extern "C" int64_t switch2host_memory_used(void);

// A boot stage on the shared clock (ms since the host started; see code_patch.c).
static void boot_mark(const char *stage)
{
    printf("[boot %7.3f s] %s\n", switch2host_uptime_ms() / 1000.0, stage);
}
extern "C" void __attribute__((noreturn)) __libnx_exit(int rc);
extern "C" void splash_start(int smapi);
extern "C" void splash_stop(void);
extern "C" void splash_sound_stop(void);
extern "C" Waiter exit_hook_waiter(void);
extern "C" int exit_hook_code(void);
extern "C" void exit_hook_pause_threads(void);
extern "C" int coreclr_shutdown(void *hostHandle, unsigned int domainId);
extern "C" void switch2_coreclr_set_trace(int enabled);

// System.Native entry points the STS2 shim lacks (system_native_extra.c).
extern "C" void *hello_extra_resolve(const char *library_name, const char *entrypoint_name);
// Logging stand-ins for what nobody resolves (missing_stubs.c).
extern "C" void *hello_missing_stub(const char *library_name, const char *entrypoint_name);
#ifdef HOST_APP_MONOGAME
// MonoGame's dlopen/dlsym/uname (source-mg/mg_native.c).
extern "C" void *mg_resolve(const char *library_name, const char *entrypoint_name);
extern "C" void SDL_SetMainReady(void);
#ifdef HOST_APP_STARDEW
extern "C" void switch2host_read_ahead_start(void);
extern "C" int first_start_files(char *text, size_t length);
extern "C" void first_start_icon(void);
#endif
extern "C" void mg_set_app_dir(const char *directory);
#endif

static void *hello_pinvoke_override(const char *library_name, const char *entrypoint_name)
{
    void *p = switch2_system_native_resolve(library_name, entrypoint_name);
    if (!p)
        p = hello_extra_resolve(library_name, entrypoint_name);
#ifdef HOST_APP_MONOGAME
    if (!p)
        p = mg_resolve(library_name, entrypoint_name);
#endif
    if (!p) {
        fprintf(stderr, "PINVOKE MISSING: %s!%s (stand-in returns -1)\n", library_name, entrypoint_name);
        p = hello_missing_stub(library_name, entrypoint_name);
    }
    return p;
}

// Adds every *.dll in dir to the trusted platform assembly list.
static int add_assemblies(std::string &tpa, const char *dir)
{
    DIR *d = opendir(dir);
    if (!d) {
        fprintf(stderr, "cannot open %s\n", dir);
        return 0;
    }
    int count = 0;
    while (struct dirent *e = readdir(d)) {
        size_t n = strlen(e->d_name);
        if (n > 4 && strcmp(e->d_name + n - 4, ".dll") == 0) {
            // CoreCLR did not load "Stardew Valley.dll" from the TPA list (FileNotFound, and the
            // load context's Resolving event never ran). Leave names with spaces off the list:
            // the launcher loads those by path.
            if (strchr(e->d_name, ' ')) {
                printf("TPA: leaving out \"%s\" (space in the name)\n", e->d_name);
                continue;
            }
            if (!tpa.empty())
                tpa += ":";
            tpa += dir;
            tpa += "/";
            tpa += e->d_name;
            count++;
        }
    }
    closedir(d);
    return count;
}

#ifdef HOST_APP_STARDEW
// SMAPI mode: StardewModdingAPI.dll is in the app folder and vanilla.txt is not (the launcher
// makes the same choice).
static bool smapi_mode()
{
    struct stat st;
    return stat(SDMC_APP_DIR "/StardewModdingAPI.dll", &st) == 0 && stat(SDMC_APP_DIR "/vanilla.txt", &st) != 0;
}

// Timing test only: tiered.txt in the app folder turns tiered compilation on under SMAPI.
//   empty (or anything else): quick first-pass compiles only; methods are never compiled again,
//     so Harmony's patches stay in place, but game code runs unoptimized (slower frames).
//   "full": normal tiering, with optimized recompiles that can drop Harmony's patches.
// 0: off (the default), 1: quick only, 2: full.
static int tiered_test()
{
    FILE *f = fopen(SDMC_APP_DIR "/tiered.txt", "r");
    if (!f)
        return 0;
    char word[8] = {0};
    fread(word, 1, sizeof(word) - 1, f);
    fclose(f);
    return strncmp(word, "full", 4) == 0 ? 2 : 1;
}
#endif

static int run_dotnet()
{
    // Same runtime settings as the STS2 port (see its gd_mono.cpp for the reasons),
    // except tiering, which we leave at the default so the test measures plain JIT.
    // as many as the process may use (exit_hook.c spreads the threads over them)
    char processors[8];
    snprintf(processors, sizeof processors, "%d", switch2host_core_count());
    setenv("DOTNET_PROCESSOR_COUNT", processors, 1);
    printf("cores: %d for the runtime\n", switch2host_core_count());
    setenv("DOTNET_DefaultStackSize", "180000", 1);
    setenv("TZ", "", 1);
    // HOME for the native side too (SystemNative_SearchPath, getenv): .NET's
    // Environment.SetEnvironmentVariable changes only the managed copy on Unix.
    mkdir(SWITCH2_WORKING_DIRECTORY "/home", 0777);
    // Environment.GetFolderPath returns "" for a folder that does not exist; on the osx runtime
    // pack ApplicationData is ~/Library/Application Support (games keep settings and saves there).
    mkdir(SWITCH2_WORKING_DIRECTORY "/home/Library", 0777);
    mkdir(SWITCH2_WORKING_DIRECTORY "/home/Library/Application Support", 0777);
    mkdir(SWITCH2_WORKING_DIRECTORY "/home/Library/Caches", 0777);
    mkdir(SWITCH2_WORKING_DIRECTORY "/home/Documents", 0777);
    setenv("HOME", SWITCH2_WORKING_DIRECTORY "/home", 1);
    setenv("DOTNET_ReadyToRun", "0", 1);
    setenv("DOTNET_EnableWriteXorExecute", "1", 1);
    setenv("DOTNET_gcConcurrent", "0", 1);
    setenv("DOTNET_gcConservative", "1", 1);
    // Memory: what the kernel gives this process (holding R at launch: the full application
    // budget). The runtime's own view comes from the port's sysconf, which always says 8 GiB.
    printf("memory: %lld MiB for the process, %lld MiB in use at start\n",
           (long long)(switch2host_memory_total() >> 20), (long long)(switch2host_memory_used() >> 20));
    // Young-generation (gen0) budget: the runtime can't read the CPU's cache size here, so it
    // falls back to a few MiB and collected 10-20 times a second in game. 64 MiB: far fewer
    // collections, each no slower (they cost per surviving object, not per byte allocated).
    // (256 MiB, with GCgen0MaxBudget, was tried: every collection became a gen1 one and a gen2
    // collection of 1.6 s came every 25-50 s in game.) gen0_mib.txt in the app folder (a number of
    // MiB) picks another budget; gc_default.txt leaves the runtime's default, for comparison.
    {
        struct stat st;
        if (stat(APP_DIR "/gc_default.txt", &st) == 0)
            printf("GC: default gen0 budget (gc_default.txt)\n");
        else {
            long mib = 64;
            FILE *f = fopen(APP_DIR "/gen0_mib.txt", "r");
            if (f) {
                long value = 0;
                if (fscanf(f, "%ld", &value) == 1 && value >= 4 && value <= 2048)
                    mib = value;
                fclose(f);
            }
            char hex[32];
            snprintf(hex, sizeof hex, "%lx", mib << 20);
            setenv("DOTNET_GCgen0size", hex, 1);
            printf("GC: gen0 budget %ld MiB (gen0_mib.txt picks another; gc_default.txt for the runtime's default)\n", mib);
        }
    }
#ifdef HOST_APP_STARDEW
    // gc_cores.txt: collect garbage on four cores at once (.NET's "server" GC), while the game waits. Each of
    // its four heaps has its own segments, which are real memory here, so those are small: 1 GiB in all at the
    // start. The young generation's budget is for each heap, 128 MiB together.
    {
        struct stat st;
        if (stat(APP_DIR "/gc_cores.txt", &st) == 0) {
            setenv("DOTNET_gcServer", "1", 1);
            setenv("DOTNET_GCHeapCount", "4", 1);
            setenv("DOTNET_GCNoAffinitize", "1", 1);
            setenv("DOTNET_GCSegmentSize", "8000000", 1); // hex: 128 MiB, and half of that for large objects
            setenv("DOTNET_GCgen0size", "2000000", 1);    // 32 MiB
            printf("GC: on four cores (gc_cores.txt; this is a test, delete the file if anything goes wrong)\n");
        }
    }
    setenv("DOTNET_InitialExecMemoryPercent", "0", 1); // saves 1 GiB; see __wrap_getrlimit in big_alloc.c
#endif
    setenv("DOTNET_HOST_PATH", MAIN_ASSEMBLY, 1);

    std::string tpa;
    int runtime_count = add_assemblies(tpa, RUNTIME_DIR);
#ifdef HOST_APP_STARDEW
    // Only the launcher goes on the list. A trusted assembly's Location is its path as listed,
    // "sdmc:/...", which .NET's path code reads as relative: SMAPI (and mods) open assemblies by
    // Location ("/switch/stardew/sdmc:/switch/stardew/MonoGame.Framework.dll" was not found).
    // The launcher's Resolving handler loads the rest from "/switch/stardew/..." instead.
    int app_count = 1;
    tpa += ":" MAIN_ASSEMBLY;
#else
    int app_count = add_assemblies(tpa, APP_DIR);
#endif
    printf("TPA: %d runtime + %d app assemblies\n", runtime_count, app_count);
    if (runtime_count == 0) {
        fprintf(stderr, "No runtime assemblies in " RUNTIME_DIR "\n");
        return 2;
    }

    char override_address[32];
#ifndef HOST_APP_STARDEW
    auto smapi_mode = [] { return false; };
    auto tiered_test = [] { return 0; };
#endif
    if (smapi_mode() && tiered_test()) {
        if (tiered_test() == 1)
            setenv("DOTNET_TC_CallCounting", "0", 1); // never promote: no recompiles behind Harmony
        printf("TIMING TEST: tiered.txt found, tiered compilation ON (%s) under SMAPI. Not for normal "
               "play: %s. Delete tiered.txt afterwards.\n",
               tiered_test() == 1 ? "quick first-pass compiles only" : "full, with recompiles",
               tiered_test() == 1 ? "game code runs unoptimized" : "mods' Harmony patches can stop working");
    }
    snprintf(override_address, sizeof(override_address), "%p", (void *)hello_pinvoke_override);

    const char *keys[] = {
        "TRUSTED_PLATFORM_ASSEMBLIES",
        "APP_PATHS",
        "APP_CONTEXT_BASE_DIRECTORY",
        "NATIVE_DLL_SEARCH_DIRECTORIES",
        "PINVOKE_OVERRIDE",
        "System.Globalization.Invariant",
        "System.Runtime.CompilerServices.RuntimeFeature.IsDynamicCodeSupported",
        "System.Diagnostics.Tracing.EventSource.IsSupported",
        "System.Runtime.TieredCompilation",
    };
    const char *values[] = {
        tpa.c_str(),
#ifdef HOST_APP_STARDEW
        RUNTIME_DIR, // not the app folder: probing there would list app assemblies as "sdmc:/..." too
#else
        APP_DIR,
#endif
        // The game's MonoGame finds Content/ from here (TitleContainer.Location), with managed
        // path code that wants a rooted Unix path, as the managed side always sees.
#ifdef HOST_APP_STARDEW
        SWITCH2_WORKING_DIRECTORY "/",
#else
        APP_DIR "/",
#endif
        APP_DIR,
        override_address,
        // Invariant culture: the STS2 port ships ICU support, but a hello world does not need it.
        "true",
        // Unlike STS2, say yes: SMAPI and Harmony need Reflection.Emit, and this test checks it.
        "true",
        // No ETW/EventPipe consumers on the console. With it on, Parallel.For failed in
        // ParallelEtwProvider's type initializer.
        "false",
        // Under SMAPI, Harmony patches a method by writing a jump into its compiled code. Tiered
        // compilation would later compile the method again (tier 1) and route calls to the new,
        // unpatched code, so compile each method once, fully optimized.
        smapi_mode() && !tiered_test() ? "false" : "true",
    };
    const int count = sizeof(keys) / sizeof(keys[0]);

    void *handle = nullptr;
    unsigned int domain = 0;
    boot_mark("starting the runtime");
    u64 t0 = armGetSystemTick();
    int rc = coreclr_initialize(MAIN_ASSEMBLY, HOST_ASSEMBLY, count, keys, values, &handle, &domain);
    printf("coreclr_initialize rc=0x%08x (%llu ms)\n", rc,
           (unsigned long long)(armTicksToNs(armGetSystemTick() - t0) / 1000000));
    if (rc != 0)
        return 3;

    int (*run)() = nullptr;
    rc = coreclr_create_delegate(handle, domain, HOST_ASSEMBLY, HOST_PROGRAM_TYPE, "Run",
                                 (void **)&run);
    printf("coreclr_create_delegate rc=0x%08x\n", rc);
    if (rc != 0 || !run)
        return 4;

    boot_mark("runtime ready; calling the launcher");
    int result = run();
    printf("Program.Run returned %d\n", result);
    return result;
}

static int g_result = -1;

static void worker(void *)
{
    g_result = run_dotnet();
}

int main(int argc, char *argv[])
{
    switch2host_mark_start();
    mkdir("sdmc:/switch", 0777);
    mkdir(APP_DIR, 0777);
    freopen(APP_DIR "/native.log", "w", stdout);
    setvbuf(stdout, NULL, _IOLBF, 0);
    dup2(fileno(stdout), fileno(stderr));
    setvbuf(stderr, NULL, _IOLBF, 0);
    printf(HOST_APP_NAME " starting (host built " __DATE__ " " __TIME__ " UTC)\n");
    boot_mark("host started");
    exit_hook_init();

    // A run that ended back in hbmenu leaves the runtime's threads parked in this process (see
    // the end of main). Started again in the same process, .NET hangs in its first garbage
    // collection (found by the STS2 port), so say so and end the process instead: the next
    // launch from HOME gets a fresh one. The process is recognized by its kernel random entropy
    // (different in every process), saved at exit. (svcGetThreadList, tried first, isn't
    // allowed here: the process died on it.)
    {
        u64 entropy = 0;
        svcGetInfo(&entropy, InfoType_RandomEntropy, INVALID_HANDLE, 0);
        unsigned long long saved = 0;
        FILE *marker = fopen(APP_DIR "/.exited_to_hbmenu", "r");
        if (marker) {
            if (fscanf(marker, "%llx", &saved) != 1)
                saved = 0;
            fclose(marker);
            remove(APP_DIR "/.exited_to_hbmenu");
        }
        if (entropy && saved == entropy) {
            printf("started again in the process of an earlier run: asking for a fresh start\n");
            fflush(nullptr);
            ErrorApplicationConfig config;
            if (R_SUCCEEDED(errorApplicationCreate(&config, "Stardew Valley needs a fresh start.",
                    "Stardew Valley was already run in this session of the homebrew menu, and can't start "
                    "twice in one session.\n\nPress HOME, close the homebrew menu (or the game it runs "
                    "in), then open it again and start Stardew Valley.")))
                errorApplicationShow(&config);
            svcExitProcess();
        }
    }
#ifdef HOST_APP_STARDEW
    // The game's files and the icon, after installing or updating (source-mg/first_start.c).
    {
        static char missing[1024];
        if (first_start_files(missing, sizeof missing)) {
            static char details[1600];
            snprintf(details, sizeof details, "These files of your copy of Stardew Valley aren't in /switch/stardew on the SD card "
                     "yet:\n\n%s\nCopy the game's whole Contents folder there (see INSTALL.txt), then start this again.", missing);
            fflush(nullptr);
            ErrorApplicationConfig config;
            if (R_SUCCEEDED(errorApplicationCreate(&config, "Some of the game's files are missing. See Details.", details)))
                errorApplicationShow(&config);
            return 0;
        }
        first_start_icon();
    }
    // Faster CPU while everything loads (SwitchTweaks ends it at the title screen).
    switch2host_cpu_boost(1);
    // Reads the files the last start used before the game asks for them (source-mg/stat_cache.c).
    if (smapi_mode())
        switch2host_read_ahead_start();
    // A picture and a status line until the game draws (source-mg/splash.c).
    {
        struct stat no_splash;
        if (stat(APP_DIR "/no_splash.txt", &no_splash) != 0)
            splash_start(smapi_mode());
    }
#endif
#ifdef HOST_APP_MONOGAME
    // MonoGame calls SDL_Init itself, without SDL_main.
    SDL_SetMainReady();
    mg_set_app_dir(APP_DIR);
#endif

    // Like STS2, run the runtime on a thread with a large stack.
    const size_t stack_size = 32 * 1024 * 1024;
    void *stack = memalign(4096, stack_size);
    Thread thread;
    Result r = threadCreate(&thread, worker, nullptr, stack, stack_size, 0x2c, -2);
    if (R_SUCCEEDED(r))
        r = threadStart(&thread);
    if (R_FAILED(r)) {
        printf("threadCreate/Start failed: 0x%x\n", r);
    } else {
        // The runtime ends either by returning or by calling exit() (Environment.Exit), which
        // exit_hook.c hands over to us here.
        s32 which = -1;
        waitMulti(&which, UINT64_MAX, waiterForThread(&thread), exit_hook_waiter());
        if (which == 0) {
            threadWaitForExit(&thread);
            threadClose(&thread);
        } else {
            g_result = exit_hook_code();
            printf("the runtime called exit(%d)\n", g_result);
        }
    }
#ifdef HOST_APP_STARDEW
    splash_stop(); // if the game never made its window
    splash_sound_stop();
    switch2host_cpu_boost(0);
#endif
    printf("done, result %d\n", g_result);
    fflush(nullptr);

    // Back to hbmenu: returning from main ends through libnx's normal exit, and hbloader then
    // loads hbmenu (it parks the threads the runtime leaves behind). A second start of the game
    // in that same process is caught at the top of main. With exit_to_home.txt in the app folder,
    // end the process instead, which returns to HOME.
    struct stat st;
    if (stat(APP_DIR "/exit_to_home.txt", &st) == 0)
        svcExitProcess();
    {
        u64 entropy = 0;
        svcGetInfo(&entropy, InfoType_RandomEntropy, INVALID_HANDLE, 0);
        FILE *marker = fopen(APP_DIR "/.exited_to_hbmenu", "w");
        if (marker) {
            fprintf(marker, "%llx\n", (unsigned long long)entropy);
            fclose(marker);
        }
    }
    envSetNextLoad("sdmc:/hbmenu.nro", "sdmc:/hbmenu.nro");
    printf("back to hbmenu\n");
    fflush(nullptr);
    // Nothing of the runtime may run once libnx tears down and hbloader reuses the memory.
    exit_hook_pause_threads();
    // Straight to libnx's exit (services closed, back to hbloader), skipping the C library's:
    // its atexit handlers and static destructors (the runtime's among them) and stdio cleanup
    // can wait on locks or threads that are now paused, which left a black screen.
    __libnx_exit(0);
}
