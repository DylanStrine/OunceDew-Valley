// SPDX-License-Identifier: MIT
//
// A home for big memory blocks (4 MiB and up): the GC's heap segments (128/256 MiB) and the graphics
// driver's memory (16 MiB pieces, which hold the textures).
//
// libounce's malloc (mimalloc) keeps the heap in 32 MiB chunks. A block of 4 to 32 MiB can't cross
// from one chunk into the next, and a bigger one only starts in an empty chunk. The driver's pieces
// are a little over 16 MiB, so each chunk holds one and can't hold a second: with a big mod pack the
// driver was refused memory (textures came out wrong) while 1.5 GiB was free.
//
// Here big blocks come out of a large extent, packed side by side in 64 KiB pages: the GC's segments
// from its start, the rest from its end, so that what the GC frees stays in one piece. The extent is set
// aside when the first block is asked for. It used to be many small ones, as they were needed: after
// a few hours, 700 MiB of them was in pieces too small for a segment, and the GC did full collections
// (about 1 s each) all the time. If it's full, smaller ones are added, and an empty one of those goes
// back. If there's no room for an extent, malloc gets the request as before. The linker sends malloc, free, realloc, malloc_usable_size and
// heapGetFreeSize here (--wrap, host/Makefile).

#if defined(HOST_APP_STARDEW) || defined(BIG_ALLOC_TEST)

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <stddef.h>

#ifdef BIG_ALLOC_TEST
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

#define PAGE 0x10000ul
#define CHUNK (32ul << 20)          // mimalloc's
#define BIG_MIN (4ul << 20)
#define SEGMENT_MIN (64ul << 20)    // from here on it's the GC (for the log)
#define EXTENT_FIRST (6912ul << 20) // what a big mod pack came to; the rest of the app uses about 1.2 GiB of 9
#define EXTENT_LEAST (1ul << 30)
#define EXTENT (1ul << 30)
#define EXTENT_SMALL (256ul << 20)
#define ROOMY (3ul << 30)           // with less than this free, extents are only as big as needed
#define MAX_EXTENTS 128
#define MAX_BLOCKS 2048

void *__real_malloc(size_t size);
void __real_free(void *p);
void *__real_realloc(void *p, size_t size);
size_t __real_malloc_usable_size(void *p);
uint64_t __real_heapGetFreeSize(void);

typedef struct { uintptr_t start, end; void *allocation; size_t used; int keep; } Extent;
typedef struct { uintptr_t start, end; } Block; // sorted by address, over all extents

static Extent g_extents[MAX_EXTENTS];
static Block g_blocks[MAX_BLOCKS];
static int g_extent_count, g_block_count;
static uintptr_t g_low = UINTPTR_MAX, g_high; // everything here is in between (only ever grows)
static size_t g_segments, g_segment_bytes, g_other, g_other_bytes, g_extent_bytes, g_refused;

// A place in the extents. For the GC's segments, the start of the smallest gap that holds it, so bigger gaps stay
// whole. For the rest, the end of the last gap that holds it, away from the GC's.
static uintptr_t place(size_t size)
{
    uintptr_t best = 0;
    size_t best_gap = SIZE_MAX;
    int best_extent = -1;
    for (int e = 0; e < g_extent_count; e++) {
        Extent *x = &g_extents[e];
        if (x->end - x->start - x->used < size)
            continue;
        uintptr_t at = x->start;
        for (int b = 0; b <= g_block_count; b++) {
            if (b < g_block_count && g_blocks[b].start < x->start)
                continue;
            int last = b == g_block_count || g_blocks[b].start >= x->end;
            uintptr_t next = last ? x->end : g_blocks[b].start;
            size_t gap = next - at;
            if (gap >= size && (size >= SEGMENT_MIN ? gap < best_gap : next - size > best)) {
                best = size >= SEGMENT_MIN ? at : next - size;
                best_gap = gap;
                best_extent = e;
            }
            if (last)
                break;
            at = g_blocks[b].end;
        }
    }
    if (!best)
        return 0;
    int i = g_block_count;
    while (i > 0 && g_blocks[i - 1].start > best)
        i--;
    memmove(&g_blocks[i + 1], &g_blocks[i], (size_t)(g_block_count - i) * sizeof *g_blocks);
    g_blocks[i].start = best;
    g_blocks[i].end = best + size;
    g_block_count++;
    g_extents[best_extent].used += size;
    return best;
}

static int add_extent(size_t size)
{
    if (g_extent_count == MAX_EXTENTS)
        return 0;
    // Whole chunks, less the page mimalloc puts in front and one to align with.
    size_t need = (size + 2 * PAGE + CHUNK - 1) & ~(CHUNK - 1);
    static int first = 1;
    int keep = first;
    size_t want = first ? EXTENT_FIRST : __real_heapGetFreeSize() >= ROOMY ? EXTENT : EXTENT_SMALL;
    first = 0;
    for (;; want = want > EXTENT_LEAST ? want - EXTENT_SMALL : want / 2) {
        if (want < need)
            want = need;
        size_t bytes = want - PAGE;
        void *allocation = __real_malloc(bytes);
        if (allocation) {
            Extent *x = &g_extents[g_extent_count++];
            x->allocation = allocation;
            x->start = ((uintptr_t)allocation + PAGE - 1) & ~(PAGE - 1);
            x->end = ((uintptr_t)allocation + bytes) & ~(PAGE - 1);
            x->used = 0;
            x->keep = keep;
            g_extent_bytes += x->end - x->start;
            if (x->start < g_low) __atomic_store_n(&g_low, x->start, __ATOMIC_RELEASE);
            if (x->end > g_high) __atomic_store_n(&g_high, x->end, __ATOMIC_RELEASE);
            return 1;
        }
        if (want == need)
            return 0;
    }
}

static void report(const char *what, size_t size, size_t segments, size_t segment_bytes, size_t other, size_t other_bytes, size_t extent_bytes)
{
    fprintf(stderr, "memory: %s %zu MiB; GC segments %zu (%zu MiB), other big blocks %zu (%zu MiB), set aside %zu MiB, free elsewhere %zu MiB\n",
            what, size >> 20, segments, segment_bytes >> 20, other, other_bytes >> 20, extent_bytes >> 20, (size_t)(__real_heapGetFreeSize() >> 20));
}

// A small block, when malloc has no room left: a page or more of the extents.
static __attribute__((noinline)) void *small_from_extents(size_t size)
{
    size_t pages = (size + PAGE - 1) & ~(PAGE - 1);
    uintptr_t at = 0;
    LOCK();
    if (g_block_count < MAX_BLOCKS && (at = place(pages))) {
        g_other++;
        g_other_bytes += pages;
    }
    UNLOCK();
    static int said;
    if (!__atomic_exchange_n(&said, 1, __ATOMIC_RELAXED))
        fprintf(stderr, "memory: malloc is full (%zu bytes wanted); small blocks now come out of the big ones' room\n", size);
    return (void *)at;
}

static __thread size_t g_exact; // set by __wrap_mmap below

void *__wrap_malloc(size_t size)
{
    if (size < BIG_MIN || size > SIZE_MAX / 2) {
        void *p = __real_malloc(size);
        return p || !size || size > SIZE_MAX / 2 ? p : small_from_extents(size);
    }
    // mmap asks for up to a page more, to align it. A block from here is aligned.
    size_t pages = g_exact && size == g_exact + 4095 ? g_exact : (size + PAGE - 1) & ~(PAGE - 1);
    LOCK();
    uintptr_t at = 0;
    if (g_block_count < MAX_BLOCKS) {
        at = place(pages);
        if (!at && add_extent(pages))
            at = place(pages);
    }
    if (at && pages >= SEGMENT_MIN) { g_segments++; g_segment_bytes += pages; }
    else if (at) { g_other++; g_other_bytes += pages; }
    size_t s = g_segments, sb = g_segment_bytes, o = g_other, ob = g_other_bytes, eb = g_extent_bytes;
    UNLOCK();
    if (at) {
        if (pages >= SEGMENT_MIN)
            report("new", size, s, sb, o, ob, eb);
        return (void *)at;
    }
    void *p = __real_malloc(size);
    if (!p) {
        size_t n = __atomic_add_fetch(&g_refused, 1, __ATOMIC_RELAXED);
        if (n <= 20 || n % 100 == 0)
            report("REFUSED", size, s, sb, o, ob, eb);
    }
    return p;
}

// The block at p, or -1. Call with the lock held.
static int find(void *p)
{
    int low = 0, high = g_block_count - 1;
    while (low <= high) {
        int mid = (low + high) / 2;
        if (g_blocks[mid].start == (uintptr_t)p)
            return mid;
        if (g_blocks[mid].start < (uintptr_t)p)
            low = mid + 1;
        else
            high = mid - 1;
    }
    return -1;
}

// Cheap test for nearly every pointer: ours start on a 64 KiB page, inside the range.
static inline int maybe_ours(void *p)
{
    return p && !((uintptr_t)p & (PAGE - 1)) && (uintptr_t)p >= __atomic_load_n(&g_low, __ATOMIC_ACQUIRE) &&
           (uintptr_t)p < __atomic_load_n(&g_high, __ATOMIC_ACQUIRE);
}

static size_t size_of(void *p)
{
    size_t size = 0;
    LOCK();
    int i = find(p);
    if (i >= 0)
        size = g_blocks[i].end - g_blocks[i].start;
    UNLOCK();
    return size;
}

void __wrap_free(void *p)
{
    if (!maybe_ours(p)) {
        __real_free(p);
        return;
    }
    LOCK();
    int i = find(p);
    if (i < 0) {
        UNLOCK();
        __real_free(p);
        return;
    }
    size_t size = g_blocks[i].end - g_blocks[i].start;
    g_block_count--;
    memmove(&g_blocks[i], &g_blocks[i + 1], (size_t)(g_block_count - i) * sizeof *g_blocks);
    if (size >= SEGMENT_MIN) { g_segments--; g_segment_bytes -= size; }
    else { g_other--; g_other_bytes -= size; }
    void *empty = NULL;
    for (int e = 0; e < g_extent_count; e++) {
        Extent *x = &g_extents[e];
        if ((uintptr_t)p < x->start || (uintptr_t)p >= x->end)
            continue;
        x->used -= size;
        if (!x->used && !x->keep) {
            empty = x->allocation;
            g_extent_bytes -= x->end - x->start;
            *x = g_extents[--g_extent_count];
        }
        break;
    }
    size_t s = g_segments, sb = g_segment_bytes, o = g_other, ob = g_other_bytes, eb = g_extent_bytes;
    UNLOCK();
    if (empty)
        __real_free(empty);
    if (size >= SEGMENT_MIN)
        report("freed", size, s, sb, o, ob, eb);
}

void *__wrap_realloc(void *p, size_t size)
{
    size_t old = maybe_ours(p) ? size_of(p) : 0;
    if (!old)
        return __real_realloc(p, size);
    if (size && size <= old && size > old / 2)
        return p;
    void *moved = __wrap_malloc(size ? size : 1);
    if (moved) {
        memcpy(moved, p, size < old ? size : old);
        __wrap_free(p);
    }
    return moved;
}

size_t __wrap_malloc_usable_size(void *p)
{
    size_t size = maybe_ours(p) ? size_of(p) : 0;
    return size ? size : __real_malloc_usable_size(p);
}

// The graphics driver plans with this, so count the room in the extents too.
uint64_t __wrap_heapGetFreeSize(void)
{
    LOCK();
    size_t room = g_extent_bytes - g_segment_bytes - g_other_bytes;
    UNLOCK();
    return __real_heapGetFreeSize() + room;
}

// For SwitchTweaks (Memory.cs), in bytes: the GC's segments, the other big blocks, the room left in
// the extents, what's free elsewhere; and how many requests were refused so far.
void switch2host_memory_state(int64_t out[5])
{
    LOCK();
    out[0] = (int64_t)g_segment_bytes;
    out[1] = (int64_t)g_other_bytes;
    out[2] = (int64_t)(g_extent_bytes - g_segment_bytes - g_other_bytes);
    UNLOCK();
    out[3] = (int64_t)__real_heapGetFreeSize();
    out[4] = (int64_t)__atomic_load_n(&g_refused, __ATOMIC_RELAXED);
}

// The GC never gave memory back. It asks mmap for a segment and one page more (to align it), returns
// the page with munmap, and later the segment. The port's munmap only takes back exactly what one mmap
// gave, and ignores anything else, so each segment the GC was done with was lost. A save makes blocks
// of up to 128 MiB, which left several behind each night, until there was no room for the next save.
// This counts what's left of each big mapping, and returns it whole once all its parts are.
//
// For a segment, the extra page isn't even taken: blocks from here are aligned already. Otherwise two
// segments of 64 MiB wouldn't fit where one of 128 MiB was.
#include <sys/types.h>
#define MAX_MAPPINGS 256
#define OS_PAGE 4096ul
typedef struct { uintptr_t start; size_t length, left; uintptr_t extra; } Mapping; // extra: the page not taken, until the GC returns it

static Mapping g_mappings[MAX_MAPPINGS]; // behind g_lock
static int g_mapping_count;

void *__real_mmap(void *address, size_t length, int protection, int flags, int fd, off_t offset);
int __real_munmap(void *address, size_t length);

void *__wrap_mmap(void *address, size_t length, int protection, int flags, int fd, off_t offset)
{
    void *p = (void *)-1;
    size_t taken = length;
    if (!address && fd < 0 && length > SEGMENT_MIN && length % (4ul << 20) == OS_PAGE) {
        taken = g_exact = length - OS_PAGE;
        p = __real_mmap(address, taken, protection, flags, fd, offset);
        g_exact = 0;
        LOCK();
        int tracked = p != (void *)-1 && !((uintptr_t)p & (PAGE - 1)) && g_mapping_count < MAX_MAPPINGS;
        if (tracked)
            g_mappings[g_mapping_count++] = (Mapping){(uintptr_t)p, taken, taken, (uintptr_t)p + taken};
        UNLOCK();
        if (tracked)
            return p;
        if (p == (void *)-1)
            return p;
        __real_munmap(p, taken); // malloc's, maybe not aligned: with the extra page then
    }
    p = __real_mmap(address, length, protection, flags, fd, offset);
    if (address || length < BIG_MIN || p == (void *)-1)
        return p;
    LOCK();
    if (g_mapping_count < MAX_MAPPINGS)
        g_mappings[g_mapping_count++] = (Mapping){(uintptr_t)p, length, length, 0};
    UNLOCK();
    return p;
}

int __wrap_munmap(void *address, size_t length)
{
    uintptr_t at = (uintptr_t)address;
    LOCK();
    // first, because another segment may start right where this one's extra page would have been
    for (int i = 0; length == OS_PAGE && i < g_mapping_count; i++) {
        if (g_mappings[i].extra == at) {
            g_mappings[i].extra = 0;
            UNLOCK();
            return 0;
        }
    }
    for (int i = 0; i < g_mapping_count; i++) {
        Mapping *m = &g_mappings[i];
        if (at < m->start || at - m->start >= m->length)
            continue;
        if (length > m->length - (at - m->start))
            break;
        m->left -= length < m->left ? length : m->left;
        if (m->left) {
            UNLOCK();
            return 0;
        }
        Mapping whole = *m;
        *m = g_mappings[--g_mapping_count];
        UNLOCK();
        return __real_munmap((void *)whole.start, whole.length);
    }
    UNLOCK();
    return __real_munmap(address, length);
}

#ifndef BIG_ALLOC_TEST
#include <sys/resource.h>

int __real_getrlimit(int resource, struct rlimit *limit);

// At startup the runtime reserves 1 GiB of addresses for compiled code. Here a reservation is real
// memory, and compiled code goes elsewhere (kaiHEN's JIT mappings), so it was 1 GiB lost: the GC
// then couldn't get new segments and did a full collection (about 3 s) every few seconds. The runtime
// takes DOTNET_InitialExecMemoryPercent (0, set in main.cpp) of the address space limit, if there
// is one. This limit is the 128 TiB the GC assumes without one, so nothing else changes.
int __wrap_getrlimit(int resource, struct rlimit *limit)
{
    if (resource != RLIMIT_AS || !limit)
        return __real_getrlimit(resource, limit);
    limit->rlim_cur = limit->rlim_max = (rlim_t)1 << 47;
    return 0;
}
#endif

#endif
