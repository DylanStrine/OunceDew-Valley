// SPDX-License-Identifier: MIT
//
// System.Native entry points that the STS2 shim (system_native_shim.h) doesn't
// have, because the game never called them. The real libSystem.Native doesn't
// compile for Switch 2 (signals, processes, sockets), so these follow
// dotnet/runtime's src/native/libs/System.Native implementations on top of
// libounce's newlib. Conventions are System.Native's: -1 with errno set on
// failure unless noted. main.cpp asks hello_extra_resolve() after the STS2
// resolver comes back empty.

#include <dirent.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <malloc.h>
#include <switch.h>

// newlib here has pread but no pwrite: seek, write, seek back (as the STS2 shim's PWrite does).
static ssize_t hello_pwrite(int fd, const void *buffer, size_t size, off_t offset)
{
    static Mutex lock;
    mutexLock(&lock);
    off_t current = lseek(fd, 0, SEEK_CUR);
    if (current < 0 || lseek(fd, offset, SEEK_SET) < 0) {
        mutexUnlock(&lock);
        return -1;
    }
    ssize_t result = write(fd, buffer, size);
    int saved = errno;
    lseek(fd, current, SEEK_SET);
    errno = saved;
    mutexUnlock(&lock);
    return result;
}

// Memory-mapped files without mmap: a mapping is a heap copy of the file's bytes, written back on
// MSync and MUnmap when it is shared and writable. .NET's MemoryMappedFile (and so XmlSerializer,
// SMAPI's libraries and mods) works on that. Two mappings of one file don't see each other's
// writes until one is flushed; nothing we run needs that.
enum { PAL_PROT_WRITE = 2, PAL_MAP_SHARED = 1, PAL_MAP_ANONYMOUS = 0x10 };
typedef struct { uint8_t *address; uint64_t size; int fd; int64_t offset; int write_back; } HelloMapping;
#define MAPPINGS 256
static HelloMapping g_mappings[MAPPINGS];
static Mutex g_mappings_lock;

static void *extra_mmap(void *address, uint64_t length, int32_t protection, int32_t flags, intptr_t fd, int64_t offset)
{
    (void)address;
    if (!length || offset < 0) {
        errno = EINVAL;
        return NULL;
    }
    uint8_t *memory = aligned_alloc(0x1000, (size_t)((length + 0xfff) & ~(uint64_t)0xfff));
    if (!memory) {
        errno = ENOMEM;
        return NULL;
    }
    memset(memory, 0, (size_t)length);
    int anonymous = (flags & PAL_MAP_ANONYMOUS) || fd < 0;
    if (!anonymous) {
        uint64_t done = 0;
        while (done < length) {
            ssize_t r = pread((int)fd, memory + done, (size_t)(length - done), (off_t)(offset + (int64_t)done));
            if (r < 0) {
                int e = errno;
                free(memory);
                errno = e;
                return NULL;
            }
            if (r == 0)
                break; // past the end of the file: zeros, as mmap gives
            done += (uint64_t)r;
        }
    }
    mutexLock(&g_mappings_lock);
    int slot = -1;
    for (int i = 0; i < MAPPINGS; i++)
        if (!g_mappings[i].address) { slot = i; break; }
    if (slot >= 0) {
        int write_back = !anonymous && (flags & PAL_MAP_SHARED) && (protection & PAL_PROT_WRITE);
        g_mappings[slot] = (HelloMapping){memory, length, write_back ? dup((int)fd) : -1, offset, write_back};
    }
    mutexUnlock(&g_mappings_lock);
    if (slot < 0) {
        free(memory);
        errno = ENOMEM;
        return NULL;
    }
    return memory;
}

static HelloMapping *find_mapping(const uint8_t *address)
{
    for (int i = 0; i < MAPPINGS; i++)
        if (g_mappings[i].address && address >= g_mappings[i].address && address < g_mappings[i].address + g_mappings[i].size)
            return &g_mappings[i];
    return NULL;
}

static void write_back(HelloMapping *m, const uint8_t *from, uint64_t length)
{
    if (!m->write_back || m->fd < 0)
        return;
    uint64_t start = (uint64_t)(from - m->address);
    if (start + length > m->size)
        length = m->size - start;
    uint64_t done = 0;
    while (done < length) {
        ssize_t r = hello_pwrite(m->fd, from + done, (size_t)(length - done), (off_t)(m->offset + (int64_t)(start + done)));
        if (r <= 0)
            break;
        done += (uint64_t)r;
    }
}

static int32_t extra_munmap(void *address, uint64_t length)
{
    (void)length;
    mutexLock(&g_mappings_lock);
    HelloMapping *m = find_mapping(address);
    if (m && m->address == address) {
        write_back(m, m->address, m->size);
        if (m->fd >= 0)
            close(m->fd);
        free(m->address);
        *m = (HelloMapping){0};
    }
    mutexUnlock(&g_mappings_lock);
    return 0;
}

static int32_t extra_msync(void *address, uint64_t length, int32_t flags)
{
    (void)flags;
    mutexLock(&g_mappings_lock);
    HelloMapping *m = find_mapping(address);
    if (m)
        write_back(m, address, length);
    mutexUnlock(&g_mappings_lock);
    return 0;
}

static int32_t extra_madvise(void *address, uint64_t length, int32_t advice)
{
    (void)address; (void)length; (void)advice;
    return 0;
}

static intptr_t extra_shm_open(const char *name, int32_t flags, int32_t mode)
{
    (void)name; (void)flags; (void)mode;
    errno = ENOTSUP;
    return -1;
}

// More of System.Native that .NET libraries (and so SMAPI and mods) can reach. Functions that
// return a pointer must not get the generic -1 stand-in (a bad pointer the caller then uses).
static void *extra_aligned_alloc(uintptr_t alignment, uintptr_t size)
{
    if (alignment < sizeof(void *))
        alignment = sizeof(void *);
    size = (size + alignment - 1) & ~(alignment - 1);
    return aligned_alloc(alignment, size ? size : alignment);
}

static void extra_aligned_free(void *pointer)
{
    free(pointer);
}

static void *extra_aligned_realloc(void *pointer, uintptr_t alignment, uintptr_t size)
{
    void *result = extra_aligned_alloc(alignment, size);
    if (result && pointer) {
        // The old size isn't known; malloc_usable_size gives at least what was asked.
        size_t old = malloc_usable_size(pointer);
        memcpy(result, pointer, old < size ? old : size);
        free(pointer);
    }
    return result;
}

static int32_t extra_get_os_architecture(void)
{
    return 3; // ARCH_ARM64 (pal_runtimeinformation.h)
}

static void *extra_return_null(void)
{
    return NULL;
}

static void extra_void(void)
{
}

static void *extra_get_group_name(uint32_t gid)
{
    (void)gid;
    errno = ENOENT;
    return NULL;
}

static char *extra_mkdtemp(char *path_template)
{
    size_t length = path_template ? strlen(path_template) : 0;
    if (length < 6 || strcmp(path_template + length - 6, "XXXXXX") != 0) {
        errno = EINVAL;
        return NULL;
    }
    static const char letters[] = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
    for (int attempt = 0; attempt < 100; attempt++) {
        uint8_t random[6];
        randomGet(random, sizeof random);
        for (int i = 0; i < 6; i++)
            path_template[length - 6 + i] = letters[random[i] % (sizeof letters - 1)];
        if (mkdir(path_template, 0700) == 0)
            return path_template;
        if (errno != EEXIST)
            return NULL;
    }
    return NULL;
}

static char *extra_realpath(const char *path)
{
    struct stat st;
    if (!path || stat(path, &st) != 0)
        return NULL; // errno from stat
    return strdup(path);
}

typedef struct { void *base; uintptr_t count; } HelloIOVector;

static int64_t extra_preadv(intptr_t fd, HelloIOVector *vectors, int32_t count, int64_t offset)
{
    int64_t total = 0;
    for (int32_t i = 0; i < count; i++) {
        ssize_t r = pread((int)fd, vectors[i].base, (size_t)vectors[i].count, (off_t)(offset + total));
        if (r < 0)
            return total ? total : -1;
        total += r;
        if ((uintptr_t)r < vectors[i].count)
            break;
    }
    return total;
}

static int64_t extra_pwritev(intptr_t fd, HelloIOVector *vectors, int32_t count, int64_t offset)
{
    int64_t total = 0;
    for (int32_t i = 0; i < count; i++) {
        ssize_t r = hello_pwrite((int)fd, vectors[i].base, (size_t)vectors[i].count, (off_t)(offset + total));
        if (r < 0)
            return total ? total : -1;
        total += r;
        if ((uintptr_t)r < vectors[i].count)
            break;
    }
    return total;
}

static int32_t extra_get_host_name(char *name, int32_t length)
{
    if (!name || length <= 0)
        return -1;
    snprintf(name, (size_t)length, "%s", "switch2");
    return 0;
}

static void extra_log(const uint8_t *message, int32_t length)
{
    fprintf(stderr, "%.*s\n", (int)length, (const char *)message);
}

static void extra_syslog(int32_t priority, const char *message, const char *argument)
{
    (void)priority;
    fprintf(stderr, "syslog: %s %s\n", message ? message : "", argument ? argument : "");
}

static int32_t extra_fallocate(intptr_t fd, int64_t offset, int64_t length)
{
    (void)fd; (void)offset; (void)length;
    return 0; // preallocation is only a hint
}

// Same layout as System.Native's DirectoryEntry (pal_io.h).
typedef struct {
    const char *Name;
    int32_t NameLength;
    int32_t InodeType;
} HelloDirectoryEntry;

enum { PAL_DT_UNKNOWN = 0, PAL_DT_DIR = 4, PAL_DT_REG = 8 };
enum { PAL_SC_CLK_TCK = 1, PAL_SC_PAGESIZE = 2 };

static int32_t extra_get_unix_version(char *version, int *capacity)
{
    const char *text = "Switch 2 kaiHEN (libounce)";
    int r = snprintf(version, (size_t)*capacity, "%s", text);
    if (r >= *capacity) {
        *capacity = r + 1;
        return -1;
    }
    return 0;
}

static char *extra_get_unix_release(void)
{
    return strdup("libounce");
}

static int32_t extra_mkdir(const char *path, int32_t mode)
{
    return mkdir(path, (mode_t)mode);
}

static int32_t extra_rmdir(const char *path)
{
    int r = rmdir(path);
    if (r != 0)
        fprintf(stderr, "rmdir(\"%s\") failed: errno %d (%s)\n", path, errno, strerror(errno));
    return r;
}

static int32_t extra_rename(const char *old_path, const char *new_path)
{
    return rename(old_path, new_path);
}

static int32_t extra_access(const char *path, int32_t mode)
{
    // FAT/exFAT has no permissions: existence is what matters.
    (void)mode;
    struct stat st;
    return stat(path, &st);
}

static DIR *extra_opendir(const char *path)
{
    return opendir(path);
}

// 0 tells the managed side there is no readdir_r, so ReadDirR uses readdir.
static int32_t extra_get_readdir_r_buffer_size(void)
{
    return 0;
}

static int32_t extra_readdir_r(DIR *dir, uint8_t *buffer, int32_t buffer_size, HelloDirectoryEntry *out)
{
    (void)buffer;
    (void)buffer_size;
    errno = 0;
    struct dirent *entry = readdir(dir);
    if (!entry) {
        memset(out, 0, sizeof(*out));
        return errno != 0 ? errno : -1; // -1 is end of directory
    }
    out->Name = entry->d_name;
    out->NameLength = -1; // the managed side finds the terminating 0
    out->InodeType = PAL_DT_UNKNOWN; // the managed side stats the entry
#if defined(DT_DIR) && defined(DT_REG)
    if (entry->d_type == DT_DIR)
        out->InodeType = PAL_DT_DIR;
    else if (entry->d_type == DT_REG)
        out->InodeType = PAL_DT_REG;
#endif
    return 0;
}

static int32_t extra_closedir(DIR *dir)
{
    return closedir(dir);
}

static int32_t extra_copy_file(intptr_t source_fd, intptr_t destination_fd, int64_t source_length)
{
    (void)source_length;
    static char buffer[64 * 1024];
    for (;;) {
        ssize_t n = read((int)source_fd, buffer, sizeof(buffer));
        if (n < 0)
            return -1;
        if (n == 0)
            return 0;
        for (ssize_t done = 0; done < n;) {
            ssize_t w = write((int)destination_fd, buffer + done, (size_t)(n - done));
            if (w < 0)
                return -1;
            done += w;
        }
    }
}

// A hint only: the managed side ignores failure. Returns an errno value, not -1.
static int32_t extra_posix_fadvise(intptr_t fd, int64_t offset, int64_t length, int32_t advice)
{
    (void)fd, (void)offset, (void)length, (void)advice;
    return ENOTSUP;
}

// No Unix permissions, times or flags on the SD card's FAT/exFAT: report success.
static int32_t extra_ok_path_int(const char *path, int32_t value) { (void)path; (void)value; return 0; }
static int32_t extra_ok_fd_int(intptr_t fd, int32_t value) { (void)fd; (void)value; return 0; }
static int32_t extra_ok_path_ptr(const char *path, void *value) { (void)path; (void)value; return 0; }
static int32_t extra_ok_fd_ptr(intptr_t fd, void *value) { (void)fd; (void)value; return 0; }
static int32_t extra_ok_fd(intptr_t fd) { (void)fd; return 0; }

static int32_t extra_readlink(const char *path, char *buffer, int32_t buffer_size)
{
    (void)path, (void)buffer, (void)buffer_size;
    errno = EINVAL; // not a symbolic link
    return -1;
}

// Environment.CurrentDirectory's setter. The STS2 shim's GetCwd always answers the app folder,
// so a change of directory is accepted only to that folder (or a path that resolves there).
static int32_t extra_chdir(const char *path)
{
    if (chdir(path) == 0)
        return 0;
    errno = ENOENT;
    return -1;
}

// Environment.GetFolderPath on the osx-arm64 runtime pack asks NSSearchPathForDirectoriesInDomains
// through SystemNative_SearchPath(NSSearchPathDirectory). Answer as macOS would, under $HOME
// (main.cpp sets it to the app's home folder on the SD card). The caller frees the string.
static char *extra_search_path(int32_t directory)
{
    const char *home = getenv("HOME");
    if (!home)
        home = "/switch";
    const char *sub;
    switch (directory) {
    case 5: sub = "/Library"; break;                         // NSLibraryDirectory
    case 9: sub = "/Documents"; break;                       // NSDocumentDirectory
    case 12: sub = "/Desktop"; break;                        // NSDesktopDirectory
    case 13: sub = "/Library/Caches"; break;                 // NSCachesDirectory
    case 14: sub = "/Library/Application Support"; break;    // NSApplicationSupportDirectory
    case 15: sub = "/Downloads"; break;                      // NSDownloadsDirectory
    case 17: sub = "/Movies"; break;                         // NSMoviesDirectory
    case 18: sub = "/Music"; break;                          // NSMusicDirectory
    case 19: sub = "/Pictures"; break;                       // NSPicturesDirectory
    default: sub = ""; break;
    }
    size_t length = strlen(home) + strlen(sub) + 1;
    char *path = malloc(length);
    if (path)
        snprintf(path, length, "%s%s", home, sub);
    return path;
}

static int32_t extra_link(const char *source, const char *target)
{
    (void)source, (void)target;
    errno = ENOTSUP;
    return -1;
}

// The runtime pack is the osx-arm64 one, so File.Copy first tries macOS's clonefile.
// ENOTSUP makes it fall back to an ordinary copy (FileSystem.TryCloneFile.OSX.cs).
static int extra_clonefile(const char *source, const char *destination, int flags)
{
    (void)source, (void)destination, (void)flags;
    errno = ENOTSUP;
    return -1;
}

static int32_t extra_get_pid(void) { return 1; }
static uint32_t extra_get_id_zero(void) { return 0; }

static int64_t extra_sysconf(int32_t name)
{
    if (name == PAL_SC_CLK_TCK)
        return 100;
    if (name == PAL_SC_PAGESIZE)
        return 4096;
    errno = EINVAL;
    return -1;
}

typedef struct {
    const char *name;
    void *function;
} ExtraEntry;

// Environment.ProcessPath (SMAPI and System.Diagnostics.Process read it). The stand-in for
// missing calls returns -1, which as a char* crashed when the runtime read it. The app's NRO,
// from HOME (the host sets it to /switch/<app>/home). Freed by the caller.
static char *extra_get_process_path(void)
{
    const char *home = getenv("HOME");
    char path[512];
    size_t length = home ? strlen(home) : 0;
    if (length > 5 && strcmp(home + length - 5, "/home") == 0)
        snprintf(path, sizeof path, "%.*s/app.nro", (int)(length - 5), home);
    else
        snprintf(path, sizeof path, "/switch/app.nro");
    return strdup(path);
}

// Process support: there are no child processes, so nothing to watch for.
static int32_t extra_register_for_sigchld(void *callback)
{
    (void)callback;
    return 1;
}

static void extra_set_delayed_sigchild_handler(void *callback)
{
    (void)callback;
}

static const ExtraEntry extra_entries[] = {
    {"SystemNative_GetProcessPath", (void *)extra_get_process_path},
    {"SystemNative_RegisterForSigChld", (void *)extra_register_for_sigchld},
    {"SystemNative_SetDelayedSigChildConsoleConfigurationHandler", (void *)extra_set_delayed_sigchild_handler},
    {"SystemNative_GetUnixVersion", (void *)extra_get_unix_version},
    {"SystemNative_GetUnixRelease", (void *)extra_get_unix_release},
    {"SystemNative_MkDir", (void *)extra_mkdir},
    {"SystemNative_ChDir", (void *)extra_chdir},
    {"SystemNative_SearchPath", (void *)extra_search_path},
    {"SystemNative_RmDir", (void *)extra_rmdir},
    {"SystemNative_Rename", (void *)extra_rename},
    {"SystemNative_Access", (void *)extra_access},
    {"SystemNative_OpenDir", (void *)extra_opendir},
    {"SystemNative_GetReadDirRBufferSize", (void *)extra_get_readdir_r_buffer_size},
    {"SystemNative_ReadDirR", (void *)extra_readdir_r},
    {"SystemNative_CloseDir", (void *)extra_closedir},
    {"SystemNative_CopyFile", (void *)extra_copy_file},
    {"SystemNative_PosixFAdvise", (void *)extra_posix_fadvise},
    {"SystemNative_ChMod", (void *)extra_ok_path_int},
    {"SystemNative_FChMod", (void *)extra_ok_fd_int},
    {"SystemNative_LChflags", (void *)extra_ok_path_int},
    {"SystemNative_FChflags", (void *)extra_ok_fd_int},
    {"SystemNative_UTimensat", (void *)extra_ok_path_ptr},
    {"SystemNative_FUTimens", (void *)extra_ok_fd_ptr},
    {"SystemNative_FcntlSetFD", (void *)extra_ok_fd_int},
    {"SystemNative_FcntlGetFD", (void *)extra_ok_fd},
    {"SystemNative_ReadLink", (void *)extra_readlink},
    {"SystemNative_Link", (void *)extra_link},
    {"SystemNative_SymLink", (void *)extra_link},
    {"SystemNative_GetPid", (void *)extra_get_pid},
    {"SystemNative_GetEUid", (void *)extra_get_id_zero},
    {"SystemNative_GetEGid", (void *)extra_get_id_zero},
    {"SystemNative_SysConf", (void *)extra_sysconf},
    {"SystemNative_MMap", (void *)extra_mmap},
    {"SystemNative_MUnmap", (void *)extra_munmap},
    {"SystemNative_MSync", (void *)extra_msync},
    {"SystemNative_MAdvise", (void *)extra_madvise},
    {"SystemNative_ShmOpen", (void *)extra_shm_open},
    {"SystemNative_AlignedAlloc", (void *)extra_aligned_alloc},
    {"SystemNative_AlignedFree", (void *)extra_aligned_free},
    {"SystemNative_AlignedRealloc", (void *)extra_aligned_realloc},
    {"SystemNative_GetOSArchitecture", (void *)extra_get_os_architecture},
    {"SystemNative_CreateAutoreleasePool", (void *)extra_return_null},
    {"SystemNative_DrainAutoreleasePool", (void *)extra_void},
    {"SystemNative_GetGroupName", (void *)extra_get_group_name},
    {"SystemNative_MkdTemp", (void *)extra_mkdtemp},
    {"SystemNative_RealPath", (void *)extra_realpath},
    {"SystemNative_PReadV", (void *)extra_preadv},
    {"SystemNative_PWriteV", (void *)extra_pwritev},
    {"SystemNative_GetHostName", (void *)extra_get_host_name},
    {"SystemNative_Log", (void *)extra_log},
    {"SystemNative_LogError", (void *)extra_log},
    {"SystemNative_SysLog", (void *)extra_syslog},
    {"SystemNative_FAllocate", (void *)extra_fallocate},
    {"SystemNative_Sync", (void *)extra_void},
};

// The runtime is the osx-arm64 pack, so Environment.OSVersion asks the Objective-C runtime
// (Interop.libobjc.GetOperatingSystemVersion: objc_msgSend(objc_getClass("NSProcessInfo"),
// sel_getUid("processInfo"))). There is none here: answer nil everywhere, which that code takes
// as "no NSProcessInfo" and reports version 0.0.0, with Platform Unix. MonoGame reads
// Environment.OSVersion when it starts; unresolved, the process died with no message.
static void *extra_objc_nil(void)
{
    return NULL;
}

// hello_native.c
void hello_native_set_trace(int32_t enabled);
int32_t hello_native_jit_stats(uint64_t *out, int32_t count);
// publish_test.c
int32_t hello_native_publish_test(int32_t mode, int32_t publishes);

// code_patch.c
void *switch2host_resolve(const char *entrypoint_name);
// apple_crypto.c
void *apple_crypto_resolve(const char *entrypoint_name);

void *hello_extra_resolve(const char *library_name, const char *entrypoint_name)
{
    if (!library_name || !entrypoint_name)
        return NULL;
    if (strcmp(library_name, "Switch2Host") == 0)
        return switch2host_resolve(entrypoint_name);
    if (strstr(library_name, "System.Security.Cryptography.Native.Apple"))
        return apple_crypto_resolve(entrypoint_name);
    if (strcmp(library_name, "HelloNative") == 0) {
        if (strcmp(entrypoint_name, "set_trace") == 0)
            return (void *)hello_native_set_trace;
        if (strcmp(entrypoint_name, "jit_stats") == 0)
            return (void *)hello_native_jit_stats;
        if (strcmp(entrypoint_name, "publish_test") == 0)
            return (void *)hello_native_publish_test;
        return NULL;
    }
    if (strstr(library_name, "libobjc")) {
        fprintf(stderr, "objc stub: %s -> nil\n", entrypoint_name);
        return (void *)extra_objc_nil;
    }
    // Apple frameworks (HttpClient asks CFNetwork for proxy settings): every call answers
    // NULL/0, which that code takes as "no proxy". The generic -1 stand-in handed back -1 as a
    // CFTypeRef that later went to CFRelease.
    if (strstr(library_name, "CoreFoundation.framework") || strstr(library_name, "CFNetwork.framework"))
        return (void *)extra_objc_nil;
    if (strcmp(library_name, "libc") == 0 && strcmp(entrypoint_name, "clonefile") == 0)
        return (void *)extra_clonefile;
    if (!strstr(library_name, "System.Native"))
        return NULL;
    for (size_t i = 0; i < sizeof(extra_entries) / sizeof(extra_entries[0]); i++) {
        if (strcmp(extra_entries[i].name, entrypoint_name) == 0)
            return extra_entries[i].function;
    }
    return NULL;
}
