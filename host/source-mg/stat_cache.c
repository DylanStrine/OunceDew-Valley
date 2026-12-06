// SPDX-License-Identifier: MIT
//
// Remembers what stat and lstat answered for the Mods and Content folders.
//
// "Does this file exist?" costs about 0.7 ms on the SD card. Content Patcher asks it for each patch
// of each content pack, and asks again whenever it goes over its patches: with a big mod pack those
// questions were about half of the first minute after the title screen appears.
//
// The answer (found, with the size and times, or not found) is kept until something changes the
// path. Everything in the process that changes a file goes through the functions below, which the
// linker sends here (--wrap, host/Makefile). A path that has been opened for writing is never
// remembered again, because its size can change at any time. no_file_check_cache.txt in the game
// folder turns this off.

#if defined(HOST_APP_STARDEW) || defined(STAT_CACHE_TEST)

#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#ifdef STAT_CACHE_TEST
#include <pthread.h>
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
#define LOCK() pthread_mutex_lock(&g_lock)
#define UNLOCK() pthread_mutex_unlock(&g_lock)
#else
#include <switch.h>
static Mutex g_lock;
#define LOCK() mutexLock(&g_lock)
#define UNLOCK() mutexUnlock(&g_lock)
#endif

int __real_stat(const char *path, struct stat *out);
int __real_lstat(const char *path, struct stat *out);
int __real_open(const char *path, int flags, ...);
int __real_unlink(const char *path);
int __real_rename(const char *from, const char *to);
int __real_mkdir(const char *path, mode_t mode);
int __real_rmdir(const char *path);

#define MAX_KEY 768
#define SLOTS 0x20000u          // pointers: 1 MiB
#define MAX_ENTRIES 0x10000u    // up to about 15 MiB of entries, if a mod pack has that many files

enum { UNKNOWN, FOUND, MISSING };
enum { NOT_LOOKED, ON, OFF };
typedef struct {
    uint64_t hash;
    uint32_t epoch;     // the answer counts only while this is g_epoch
    uint8_t state;
    uint8_t written;    // opened for writing at some point: always ask the SD card
    struct stat st;
    char path[];
} Entry;

// All of this is behind g_lock.
static Entry **g_slots;
static uint32_t g_entries, g_epoch = 1;
static uint64_t g_changes;      // goes up before and after each change to a file
static int g_mode;
static uint64_t g_remembered, g_asked;

// The path as the key: no "sdmc:", lowercase (the card ignores case), "." and ".." and doubled or
// trailing slashes resolved. Returns 0 for a path that isn't absolute or is too long.
static size_t make_key(const char *path, char *key)
{
    if (strncmp(path, "sdmc:", 5) == 0)
        path += 5;
    if (*path != '/')
        return 0;
    size_t n = 0;
    while (*path) {
        while (*path == '/')
            path++;
        const char *end = path;
        while (*end && *end != '/')
            end++;
        size_t length = (size_t)(end - path);
        if (length == 2 && path[0] == '.' && path[1] == '.') {
            while (n && key[--n] != '/')
                ;
        } else if (length && !(length == 1 && path[0] == '.')) {
            if (n + length + 2 > MAX_KEY)
                return 0;
            key[n++] = '/';
            for (size_t i = 0; i < length; i++) {
                char c = path[i];
                key[n++] = c >= 'A' && c <= 'Z' ? (char)(c + 32) : c;
            }
        }
        path = end;
    }
    key[n] = 0;
    return n;
}

static int covered(const char *key)
{
    static const char mods[] = "/switch/stardew/mods/", content[] = "/switch/stardew/content/";
    return strncmp(key, mods, sizeof mods - 1) == 0 || strncmp(key, content, sizeof content - 1) == 0;
}

static uint64_t hash_key(const char *key)
{
    uint64_t h = 14695981039346656037ull;
    for (; *key; key++)
        h = (h ^ (uint8_t)*key) * 1099511628211ull;
    return h ^ (h >> 32);
}

// With the lock. Adds the path if asked to and there's room.
static Entry *find(const char *key, size_t length, int add)
{
    if (!g_slots && (!add || !(g_slots = calloc(SLOTS, sizeof *g_slots))))
        return NULL;
    uint64_t hash = hash_key(key);
    uint32_t i = (uint32_t)hash & (SLOTS - 1);
    for (; g_slots[i]; i = (i + 1) & (SLOTS - 1))
        if (g_slots[i]->hash == hash && strcmp(g_slots[i]->path, key) == 0)
            return g_slots[i];
    if (!add || g_entries >= MAX_ENTRIES)
        return NULL;
    Entry *e = calloc(1, sizeof *e + length + 1);
    if (!e)
        return NULL;
    e->hash = hash;
    memcpy(e->path, key, length + 1);
    g_slots[i] = e;
    g_entries++;
    return e;
}

static int cached_stat(const char *path, struct stat *out, int (*real)(const char *, struct stat *))
{
    char key[MAX_KEY];
    size_t length;
    if (!path || !out || !(length = make_key(path, key)) || !covered(key))
        return real(path, out);

    LOCK();
    if (g_mode == NOT_LOOKED) {
        struct stat st;
        g_mode = __real_stat("/switch/stardew/no_file_check_cache.txt", &st) == 0 ? OFF : ON;
    }
    if (g_mode == OFF) {
        UNLOCK();
        return real(path, out);
    }
    Entry *e = find(key, length, 0);
    if (e && !e->written && e->state != UNKNOWN && e->epoch == g_epoch) {
        int found = e->state == FOUND;
        if (found)
            *out = e->st;
        g_remembered++;
        UNLOCK();
        if (found)
            return 0;
        errno = ENOENT;
        return -1;
    }
    uint64_t changes = g_changes;
    g_asked++;
    UNLOCK();

    int result = real(path, out);
    int error = errno;
    if (result == 0 || error == ENOENT) {
        LOCK();
        // Not if anything changed meanwhile: this answer may be from before the change.
        if (changes == g_changes && (e = find(key, length, 1)) && !e->written) {
            e->state = result == 0 ? FOUND : MISSING;
            e->epoch = g_epoch;
            if (result == 0)
                e->st = *out;
        }
        UNLOCK();
    }
    errno = error;
    return result;
}

// Called before and after a change to a path. If this can't keep track of the path (it isn't
// absolute, or there's no room for it), everything is forgotten, and the memory is turned off for
// good if the path is being written to.
static void changed(const char *path, int writing)
{
    int error = errno;
    char key[MAX_KEY];
    size_t length = path ? make_key(path, key) : 0;
    if (!length || covered(key)) {
        LOCK();
        g_changes++;
        Entry *e = length ? find(key, length, writing) : NULL;
        if (e) {
            e->state = UNKNOWN;
            e->written |= (uint8_t)writing;
        } else if (writing) {
            g_mode = OFF;
        } else if (!length) {
            g_epoch++;
        }
        UNLOCK();
    }
    errno = error;
}

int __wrap_stat(const char *path, struct stat *out) { return cached_stat(path, out, __real_stat); }
int __wrap_lstat(const char *path, struct stat *out) { return cached_stat(path, out, __real_lstat); }

int __wrap_open(const char *path, int flags, ...)
{
    int mode = 0;
    if (flags & O_CREAT) {
        va_list args;
        va_start(args, flags);
        mode = va_arg(args, int);
        va_end(args);
    }
    int writing = (flags & O_ACCMODE) != O_RDONLY || (flags & (O_CREAT | O_TRUNC | O_APPEND));
    if (writing)
        changed(path, 1);
    int fd = __real_open(path, flags, mode);
    if (writing)
        changed(path, 1);
    return fd;
}

int __wrap_unlink(const char *path)
{
    changed(path, 0);
    int result = __real_unlink(path);
    changed(path, 0);
    return result;
}

// A folder is renamed with all that's in it, so this forgets everything, unless neither path can
// hold a Mods or Content file (the saves and the graphics driver's cache are in home).
static int in_home(const char *path)
{
    char key[MAX_KEY];
    return path && make_key(path, key) && strncmp(key, "/switch/stardew/home/", 21) == 0;
}

static void forget_all(void)
{
    LOCK();
    g_changes++;
    g_epoch++;
    UNLOCK();
}

int __wrap_rename(const char *from, const char *to)
{
    if (in_home(from) && in_home(to))
        return __real_rename(from, to);
    forget_all();
    int result = __real_rename(from, to);
    int error = errno;
    forget_all();
    errno = error;
    return result;
}

int __wrap_mkdir(const char *path, mode_t mode)
{
    changed(path, 0);
    int result = __real_mkdir(path, mode);
    changed(path, 0);
    return result;
}

int __wrap_rmdir(const char *path)
{
    changed(path, 0);
    int result = __real_rmdir(path);
    changed(path, 0);
    return result;
}

// For the log: questions answered from memory and by the SD card, the paths held, and whether it's on.
void switch2host_stat_cache_counts(uint64_t *out)
{
    LOCK();
    out[0] = g_remembered;
    out[1] = g_asked;
    out[2] = g_entries;
    out[3] = g_mode == ON;
    UNLOCK();
}

#endif
