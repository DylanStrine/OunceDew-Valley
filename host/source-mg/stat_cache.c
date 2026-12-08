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
//
// It also reads ahead. Opening a file on the SD card takes a few milliseconds, and loading a big mod
// pack opens thousands of them one after another while the CPU waits. The files asked about and read
// up to half a minute into a save are written down in order (cache/read-order.txt), and the next start
// goes through that list on a thread of its own: it asks about the files and reads them into memory
// before the game wants them. The game's open then gets a "file" that is that memory (read-only, with
// a number from FIRST_FD up). Each is handed out once, a changed file never, and at most READ_AHEAD
// bytes wait at a time. If the list is out of date the game simply reads the file itself.
// no_read_ahead.txt turns this part off.
//
// When that's over, it asks about all other files in the Mods folder. Content Patcher asks about a file the
// first time a patch uses it, often on the way into an area, so those questions are answered by then.

#if defined(HOST_APP_STARDEW) || defined(STAT_CACHE_TEST)

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#ifdef STAT_CACHE_TEST
#include <pthread.h>
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
#define LOCK() pthread_mutex_lock(&g_lock)
#define UNLOCK() pthread_mutex_unlock(&g_lock)
static pthread_cond_t g_wake = PTHREAD_COND_INITIALIZER;
#define WAIT() pthread_cond_wait(&g_wake, &g_lock)
#define WAKE() pthread_cond_broadcast(&g_wake)
#else
#include <switch.h>
#include "boot_progress.h"
static Mutex g_lock;
#define LOCK() mutexLock(&g_lock)
#define UNLOCK() mutexUnlock(&g_lock)
static CondVar g_wake;
#define WAIT() condvarWait(&g_wake, &g_lock)
#define WAKE() condvarWakeAll(&g_wake)
#endif

int __real_stat(const char *path, struct stat *out);
int __real_lstat(const char *path, struct stat *out);
int __real_open(const char *path, int flags, ...);
int __real_unlink(const char *path);
int __real_rename(const char *from, const char *to);
int __real_mkdir(const char *path, mode_t mode);
int __real_rmdir(const char *path);
ssize_t __real_read(int fd, void *buffer, size_t size);
off_t __real_lseek(int fd, off_t offset, int whence);
int __real_fstat(int fd, struct stat *out);
int __real_close(int fd);
int __real_dup(int fd);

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
    uint8_t noted;      // already in the list for the next start: 1 asked about, 2 read
    int32_t item;       // its place in g_items plus 1, if it's to be read ahead
    struct stat st;
    char path[];
} Entry;

// All of this is behind g_lock.
static Entry **g_slots;
static uint32_t g_entries, g_epoch = 1;
static uint64_t g_changes;      // goes up before and after each change to a file
static int g_mode;
static uint64_t g_remembered, g_asked;

// Reading ahead, also behind g_lock.
#define READ_AHEAD (96u << 20)      // bytes waiting to be used, at most
#define BIGGEST (16u << 20)         // bigger files are left alone
#define MAX_ITEMS 60000
#define FIRST_FD 0x40000000
#define OPEN_FILES 256
enum { WAITING, READING, READY, DONE };
typedef struct {
    char *path;
    char what;          // 's': asked about, 'r': read
    uint8_t state;
    uint32_t size;
    uint8_t *data;
    struct stat st;
} Item;
typedef struct {
    uint8_t *data;      // NULL: free
    off_t size, position;
    struct stat st;
} OpenFile;
static Item *g_items;               // from the last start, in order
static int g_item_count, g_oldest;  // nothing before g_oldest is READY
static Item *g_notes;               // for the next start (only path and what)
static int g_note_count, g_noting;
static size_t g_waiting_bytes;
static int g_recent[8], g_recent_next;
static int g_reader_running, g_stop;
static OpenFile g_open[OPEN_FILES];
static uint64_t g_used_files, g_used_bytes, g_dropped_files, g_missed_files;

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
    static const char maps[] = "/switch/stardew/cache/maps/";
    return strncmp(key, mods, sizeof mods - 1) == 0 || strncmp(key, content, sizeof content - 1) == 0 ||
           strncmp(key, maps, sizeof maps - 1) == 0;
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

// With the lock.
static int is_on(void)
{
    if (g_mode == NOT_LOOKED) {
        struct stat st;
        g_mode = __real_stat("/switch/stardew/no_file_check_cache.txt", &st) == 0 ? OFF : ON;
    }
    return g_mode == ON;
}

// Libraries are left out of reading ahead: the runtime opens some of those itself, and does more with
// the file than the functions below can do.
static int can_read_ahead(const char *key, size_t length)
{
    return covered(key) && !(length > 4 && strcmp(key + length - 4, ".dll") == 0);
}

// With the lock: write the path down for the next start, once for each use.
static void note(Entry *e, const char *path, char what)
{
    uint8_t bit = what == 's' ? 1 : 2;
    if (!g_noting || !e || (e->noted & bit) || g_note_count >= MAX_ITEMS || strchr(path, '\n'))
        return;
    if (!g_notes && !(g_notes = calloc(MAX_ITEMS, sizeof *g_notes)))
        return;
    char *copy = strdup(path);
    if (!copy)
        return;
    g_notes[g_note_count].path = copy;
    g_notes[g_note_count++].what = what;
    e->noted |= bit;
}

// "ahead": the question comes from the reading-ahead thread, not from the game.
static int cached_stat(const char *path, struct stat *out, int (*real)(const char *, struct stat *), int ahead)
{
    char key[MAX_KEY];
    size_t length;
    if (!path || !out || !(length = make_key(path, key)) || !covered(key))
        return real(path, out);

    LOCK();
    if (!is_on()) {
        UNLOCK();
        return real(path, out);
    }
    Entry *e = find(key, length, 0);
    if (e && !e->written && e->state != UNKNOWN && e->epoch == g_epoch) {
        int found = e->state == FOUND;
        if (found)
            *out = e->st;
        if (!ahead) {
            g_remembered++;
            note(e, path, 's');
        }
        UNLOCK();
        if (found)
            return 0;
        errno = ENOENT;
        return -1;
    }
    uint64_t changes = g_changes;
    if (!ahead)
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
            if (!ahead)
                note(e, path, 's');
        }
        UNLOCK();
    }
    errno = error;
    return result;
}

// With the lock: this file won't be handed out (any more).
static void drop(Item *item)
{
    if (item->state == READY) {
        free(item->data);
        item->data = NULL;
        g_waiting_bytes -= item->size;
        g_dropped_files++;
    }
    item->state = DONE;
}

static void drop_all(void)
{
    for (int i = g_oldest; i < g_item_count; i++)
        if (g_items[i].state == READY)
            drop(&g_items[i]);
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
            if (e->item)
                drop(&g_items[e->item - 1]);
        } else if (writing) {
            g_mode = OFF;
        } else if (!length) {
            g_epoch++;
            drop_all();
        }
        WAKE();
        UNLOCK();
    }
    errno = error;
}

int __wrap_stat(const char *path, struct stat *out) { return cached_stat(path, out, __real_stat, 0); }
int __wrap_lstat(const char *path, struct stat *out) { return cached_stat(path, out, __real_lstat, 0); }

// With the lock: the file as memory, as a new open file. -1 if there are too many.
static int open_memory(uint8_t *data, off_t size, const struct stat *st)
{
    for (int i = 0; i < OPEN_FILES; i++) {
        if (!g_open[i].data) {
            g_open[i].data = data;
            g_open[i].size = size;
            g_open[i].position = 0;
            g_open[i].st = *st;
            return FIRST_FD + i;
        }
    }
    return -1;
}

// The game opens a file to read it.
static int open_to_read(const char *path, int flags)
{
    char key[MAX_KEY];
    size_t length;
    if (!path || !(length = make_key(path, key)) || !can_read_ahead(key, length))
        return __real_open(path, flags, 0);

    LOCK();
    Entry *e = is_on() ? find(key, length, 1) : NULL;
    if (e && e->item) {
        int index = e->item - 1;
        Item *item = &g_items[index];
        while (item->state == READING && !g_stop) // almost there
            WAIT();
        int fd = -1;
        if (item->state == READY && !e->written) {
            fd = open_memory(item->data, (off_t)item->size, &item->st);
            if (fd >= 0) {
                item->data = NULL;
                item->state = DONE;
                g_waiting_bytes -= item->size;
                g_used_files++;
                g_used_bytes += item->size;
                note(e, path, 'r');
                g_recent[g_recent_next++ & 7] = index;
            }
        }
        if (fd < 0)
            g_missed_files++;
        drop(item);
        e->item = 0;
        WAKE();
        if (fd >= 0) {
            UNLOCK();
            return fd;
        }
    }
    UNLOCK();

    int fd = __real_open(path, flags, 0);
    if (fd >= 0 && e) {
        int error = errno;
        LOCK();
        note(e, path, 'r');
        UNLOCK();
        errno = error;
    }
    return fd;
}

static OpenFile *memory_file(int fd)
{
    return fd >= FIRST_FD && fd < FIRST_FD + OPEN_FILES && g_open[fd - FIRST_FD].data ? &g_open[fd - FIRST_FD] : NULL;
}

ssize_t __wrap_read(int fd, void *buffer, size_t size)
{
    OpenFile *f = memory_file(fd);
    if (!f)
        return __real_read(fd, buffer, size);
    if (f->position >= f->size)
        return 0;
    if (size > (size_t)(f->size - f->position))
        size = (size_t)(f->size - f->position);
    memcpy(buffer, f->data + f->position, size);
    f->position += (off_t)size;
    return (ssize_t)size;
}

off_t __wrap_lseek(int fd, off_t offset, int whence)
{
    OpenFile *f = memory_file(fd);
    if (!f)
        return __real_lseek(fd, offset, whence);
    off_t to = offset + (whence == SEEK_CUR ? f->position : whence == SEEK_END ? f->size : 0);
    if (to < 0 || (whence != SEEK_SET && whence != SEEK_CUR && whence != SEEK_END)) {
        errno = EINVAL;
        return -1;
    }
    return f->position = to;
}

int __wrap_fstat(int fd, struct stat *out)
{
    OpenFile *f = memory_file(fd);
    if (!f)
        return __real_fstat(fd, out);
    *out = f->st;
    return 0;
}

int __wrap_close(int fd)
{
    OpenFile *f = memory_file(fd);
    if (!f)
        return __real_close(fd);
    LOCK();
    uint8_t *data = f->data;
    f->data = NULL;
    UNLOCK();
    free(data);
    return 0;
}

// (For memory-mapped files. A copy, with its own position, is enough for those.)
int __wrap_dup(int fd)
{
    OpenFile *f = memory_file(fd);
    if (!f)
        return __real_dup(fd);
    uint8_t *data = malloc(f->size ? (size_t)f->size : 1);
    int copy = -1;
    if (data) {
        memcpy(data, f->data, (size_t)f->size);
        LOCK();
        copy = open_memory(data, f->size, &f->st);
        UNLOCK();
    }
    if (copy < 0) {
        free(data);
        errno = EMFILE;
    }
    return copy;
}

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
    if (!writing) {
        int fd = open_to_read(path, flags);
#ifdef HOST_APP_STARDEW
        // for the loading screen's bar
        size_t length;
        struct stat st;
        if (fd >= 0 && boot_progress_wants_files() && (length = strlen(path)) > 5 && strcasecmp(path + length - 5, ".json") == 0 &&
            __wrap_fstat(fd, &st) == 0)
            boot_progress_file(st.st_size);
#endif
        return fd;
    }
    changed(path, 1);
    int fd = __real_open(path, flags, mode);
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
    drop_all();
    WAKE();
    UNLOCK();
}

// Moving a file over another one replaces it everywhere but here: the console's file system refuses
// (EEXIST). The game saves that way, so sleeping failed. The old file is moved aside first and only
// deleted once the new one is in its place; if that fails, it's put back.
static int replace_rename(const char *from, const char *to)
{
    int result = __real_rename(from, to);
    if (result == 0 || errno != EEXIST)
        return result;
    struct stat a, b;
    char aside[1024];
    if (__real_stat(from, &a) != 0 || __real_stat(to, &b) != 0 || !S_ISREG(a.st_mode) || !S_ISREG(b.st_mode) ||
        snprintf(aside, sizeof aside, "%s.replaced", to) >= (int)sizeof aside) {
        errno = EEXIST;
        return -1;
    }
    __real_unlink(aside); // left from an earlier time: "to" exists, so it isn't needed
    if (__real_rename(to, aside) != 0) {
        int error = errno;
        printf("rename: can't move %s aside (errno %d)\n", to, error);
        errno = error;
        return -1;
    }
    if (__real_rename(from, to) != 0) {
        int error = errno;
        int back = __real_rename(aside, to);
        printf("rename: can't replace %s (errno %d), the old file is %s\n", to, error, back == 0 ? "back" : "still there as .replaced");
        errno = error;
        return -1;
    }
    if (__real_unlink(aside) != 0)
        printf("rename: can't delete %s (errno %d)\n", aside, errno);
    return 0;
}

int __wrap_rename(const char *from, const char *to)
{
    if (in_home(from) && in_home(to))
        return replace_rename(from, to);
    forget_all();
    int result = replace_rename(from, to);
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

// The list from the last start: lines of "s path" or "r path".
#define ORDER_FILE "/switch/stardew/cache/read-order.txt"
#ifndef REAL_PATH // the test's files are elsewhere
#define REAL_PATH(path) path
#endif

static void load_order(void)
{
    FILE *f = fopen(REAL_PATH(ORDER_FILE), "r");
    if (!f)
        return;
    Item *items = calloc(MAX_ITEMS, sizeof *items);
    int count = 0;
    char line[MAX_KEY + 16], key[MAX_KEY];
    while (items && count < MAX_ITEMS && fgets(line, sizeof line, f)) {
        size_t n = strlen(line);
        if (n < 4 || line[n - 1] != '\n' || line[1] != ' ' || (line[0] != 's' && line[0] != 'r'))
            continue;
        line[n - 1] = 0;
        if (!make_key(line + 2, key) || !covered(key) || !(items[count].path = strdup(line + 2)))
            continue;
        items[count++].what = line[0];
    }
    fclose(f);
    LOCK();
    g_items = items;
    for (int i = 0; i < count; i++) {
        if (items[i].what != 'r')
            continue;
        size_t length = make_key(items[i].path, key);
        Entry *e = find(key, length, 1);
        if (e && !e->item && !e->written && !(e->noted & 2))
            e->item = i + 1;
        else
            items[i].state = DONE;
    }
    g_item_count = count;
    UNLOCK();
}

// Reads a whole file. NULL if it can't, or it's empty or too big.
static uint8_t *read_file(const char *path, struct stat *st, uint32_t *size)
{
    int fd = __real_open(path, O_RDONLY, 0);
    if (fd < 0)
        return NULL;
    uint8_t *data = NULL;
    if (__real_fstat(fd, st) == 0 && st->st_size > 0 && st->st_size <= (off_t)BIGGEST && (data = malloc((size_t)st->st_size))) {
        size_t done = 0;
        while (done < (size_t)st->st_size) {
            ssize_t n = __real_read(fd, data + done, (size_t)st->st_size - done);
            if (n <= 0)
                break;
            done += (size_t)n;
        }
        if (done == (size_t)st->st_size) {
            *size = (uint32_t)done;
        } else {
            free(data);
            data = NULL;
        }
    }
    __real_close(fd);
    return data;
}

// With the lock: make room by dropping files the game seems to have passed by: those well before
// the earliest of the last 8 it used.
static int make_room(void)
{
    if (g_recent_next < 8)
        return 0;
    int passed = g_recent[0];
    for (int i = 1; i < 8; i++)
        if (g_recent[i] < passed)
            passed = g_recent[i];
    int dropped = 0;
    for (; g_oldest < passed - 1000; g_oldest++) {
        if (g_items[g_oldest].state == READY) {
            drop(&g_items[g_oldest]);
            dropped = 1;
        }
    }
    return dropped;
}

static void read_ahead(void *unused)
{
    (void)unused;
    load_order();
    for (int i = 0;; i++) {
        struct stat st;
        LOCK();
        while (i < g_item_count && g_items[i].state != WAITING)
            i++;
        while (i < g_item_count && !g_stop && g_mode != OFF && g_items[i].what == 'r' && g_waiting_bytes >= READ_AHEAD)
            if (!make_room())
                WAIT();
        if (i >= g_item_count || g_stop || g_mode == OFF) {
            g_reader_running = 0;
            WAKE();
            UNLOCK();
            return;
        }
        Item *item = &g_items[i];
        if (item->state != WAITING) {
            UNLOCK();
            continue;
        }
        if (item->what == 's') {
            item->state = DONE;
            UNLOCK();
            cached_stat(item->path, &st, __real_stat, 1);
            continue;
        }
        item->state = READING;
        uint64_t changes = g_changes;
        UNLOCK();

        uint32_t size = 0;
        uint8_t *data = read_file(item->path, &st, &size);

        LOCK();
        if (data && item->state == READING && changes == g_changes && !g_stop) {
            item->data = data;
            item->size = size;
            item->st = st;
            item->state = READY;
            g_waiting_bytes += size;
            data = NULL;
        } else {
            item->state = DONE;
        }
        WAKE();
        UNLOCK();
        free(data);
    }
}

// Called once when the app starts.
void switch2host_read_ahead_start(void)
{
    struct stat st;
    if (__real_stat("/switch/stardew/no_read_ahead.txt", &st) == 0) {
        printf("no_read_ahead.txt found: not reading ahead\n");
        return;
    }
    LOCK();
    g_noting = is_on();
    g_reader_running = g_noting;
    UNLOCK();
    if (!g_reader_running)
        return;
#ifdef STAT_CACHE_TEST
    pthread_t thread;
    if (pthread_create(&thread, NULL, (void *(*)(void *))read_ahead, NULL) == 0) {
        pthread_detach(thread);
        return;
    }
#else
    static Thread thread;
    if (R_SUCCEEDED(threadCreate(&thread, read_ahead, NULL, NULL, 0x10000, 0x2c, -2))) {
        if (R_SUCCEEDED(threadStart(&thread)))
            return;
        threadClose(&thread);
    }
#endif
    LOCK();
    g_reader_running = 0;
    UNLOCK();
}

// Ask about each file in the folder that isn't known yet. Returns how many there were.
static int64_t ask_about_all(char *path, size_t length, int depth)
{
    DIR *dir = opendir(REAL_PATH(path));
    if (!dir)
        return 0;
    int64_t asked = 0;
    struct dirent *entry;
    while ((entry = readdir(dir))) {
        size_t n = strlen(entry->d_name);
        if (entry->d_name[0] == '.' || length + n + 2 > MAX_KEY)
            continue;
        path[length] = '/';
        memcpy(path + length + 1, entry->d_name, n + 1);
        if (entry->d_type == DT_DIR) {
            if (depth < 16)
                asked += ask_about_all(path, length + 1 + n, depth + 1);
            continue;
        }
        char key[MAX_KEY];
        size_t key_length = make_key(path, key);
        struct stat st;
        LOCK();
        // not the last of the room: that's for files that get written to
        int on = g_mode == ON && g_entries < MAX_ENTRIES * 3 / 4;
        Entry *e = on && key_length ? find(key, key_length, 0) : NULL;
        int known = e && (e->written || (e->state != UNKNOWN && e->epoch == g_epoch));
        UNLOCK();
        if (!on)
            break;
        if (!known && key_length && cached_stat(path, &st, __real_stat, 1) == 0)
            asked++;
    }
    closedir(dir);
    path[length] = 0;
    return asked;
}

// Called once when loading is over: stops reading ahead, frees what wasn't used and writes the list
// for the next start. Takes a while (the SD card), so not on the main thread. out gets the files and
// bytes used from memory, the files read for nothing, the files the game got to first, and the
// number of lines written (-1 if it couldn't).
void switch2host_read_ahead_end(int64_t *out)
{
    LOCK();
    int noting = g_noting;
    g_noting = 0;
    g_stop = 1;
    WAKE();
    while (g_reader_running)
        WAIT();
    drop_all();
    Item *notes = g_notes;
    int count = g_note_count;
    g_notes = NULL;
    g_note_count = 0;
    out[0] = (int64_t)g_used_files;
    out[1] = (int64_t)g_used_bytes;
    out[2] = (int64_t)g_dropped_files;
    out[3] = (int64_t)g_missed_files;
    UNLOCK();

    out[4] = -1;
    if (!noting || !notes)
        return;
    __real_mkdir("/switch/stardew/cache", 0777);
    FILE *f = fopen(REAL_PATH(ORDER_FILE), "w");
    if (f) {
        for (int i = 0; i < count; i++)
            fprintf(f, "%c %s\n", notes[i].what, notes[i].path);
        int failed = ferror(f);
        if (fclose(f) == 0 && !failed)
            out[4] = count;
    }
    for (int i = 0; i < count; i++)
        free(notes[i].path);
    free(notes);
}

// Called once after that, also not on the main thread. Returns the number of files it asked about.
int64_t switch2host_ask_about_mods(void)
{
    char path[MAX_KEY] = "/switch/stardew/Mods";
    return ask_about_all(path, strlen(path), 0);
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
