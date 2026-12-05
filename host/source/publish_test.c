// SPDX-License-Identifier: MIT
//
// "HelloNative.publish_test": does publishing kaiHEN JIT bytes disturb a thread that is
// running code in the same memory?
//
// Several threads compiling at once killed the process silently, with no runtime error, even
// for plain generic methods. CoreCLR publishes whole RW blocks (64 KiB granules) through
// kaiHEN, so a publish often covers code another thread is executing, with unchanged bytes.
// This test does only that, without CoreCLR: worker threads call a tiny function in a kaiHEN
// JIT mapping in a loop while this thread publishes, unchanged, either
//
//   mode 0  a page of another JIT mapping (baseline),
//   mode 1  another page of the same mapping,
//   mode 2  the very page the workers are running.
//
// Each publish is preceded by jitTransitionToWritable, as CoreCLR's GetRWMapping does.
// If a mode kills the process, publishing is not safe while code in that range runs.

#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <switch.h>
#include <kaihen.h>

#define TEST_SIZE 0x10000
#define PAGE 0x1000
#define WORKERS 3

static Jit g_code;
static Jit g_other;
static int g_ready;
static volatile int g_stop;
static volatile uint64_t g_calls[WORKERS];

typedef uint64_t (*Increment)(uint64_t);

static void *Worker(void *argument)
{
    const int index = (int)(intptr_t)argument;
    Increment increment = (Increment)jitGetRxAddr(&g_code);
    uint64_t value = 0;
    while (!g_stop)
        value = increment(value);
    g_calls[index] = value;
    return NULL;
}

static int Publish(Jit *jit, size_t offset, size_t size)
{
    const KaihenJitRange range = {offset, size};
    Result rc = kaihenJitPublishRanges(jit, &range, 1);
    if (R_FAILED(rc)) {
        fprintf(stderr, "publish_test: publish offset 0x%zx failed rc=0x%08x\n", offset, rc);
        return 0;
    }
    return 1;
}

static int Setup(void)
{
    if (g_ready)
        return 1;
    Result rc = jitCreate(&g_code, TEST_SIZE);
    if (R_FAILED(rc)) {
        fprintf(stderr, "publish_test: jitCreate failed rc=0x%08x\n", rc);
        return 0;
    }
    rc = jitCreate(&g_other, TEST_SIZE);
    if (R_FAILED(rc)) {
        fprintf(stderr, "publish_test: second jitCreate failed rc=0x%08x\n", rc);
        jitClose(&g_code);
        return 0;
    }
    // Every page: "add x0, x0, #1; ret" repeated, so each page holds a callable function.
    uint32_t *rw = (uint32_t *)jitGetRwAddr(&g_code);
    for (size_t i = 0; i < TEST_SIZE / 4; i += 2) {
        rw[i] = 0x91000400;
        rw[i + 1] = 0xd65f03c0;
    }
    memcpy(jitGetRwAddr(&g_other), rw, TEST_SIZE);
    jitTransitionToWritable(&g_code);
    jitTransitionToWritable(&g_other);
    if (!Publish(&g_code, 0, TEST_SIZE) || !Publish(&g_other, 0, TEST_SIZE))
        return 0;
    Increment increment = (Increment)jitGetRxAddr(&g_code);
    if (increment(41) != 42) {
        fprintf(stderr, "publish_test: the test function returned the wrong value\n");
        return 0;
    }
    g_ready = 1;
    return 1;
}

// Returns the number of publishes done, or -1 if the test could not run.
int32_t hello_native_publish_test(int32_t mode, int32_t publishes)
{
    if (!Setup())
        return -1;
    Jit *target = mode == 0 ? &g_other : &g_code;
    // Mode 1 publishes the second half (32 KiB away from the function); mode 2 the whole
    // mapping, including the page the workers run.
    size_t offset = mode == 1 ? TEST_SIZE / 2 : 0;
    size_t size = mode == 1 ? TEST_SIZE / 2 : TEST_SIZE;

    g_stop = 0;
    pthread_t threads[WORKERS];
    for (int i = 0; i < WORKERS; i++) {
        g_calls[i] = 0;
        if (pthread_create(&threads[i], NULL, Worker, (void *)(intptr_t)i) != 0) {
            fprintf(stderr, "publish_test: pthread_create failed\n");
            g_stop = 1;
            for (int j = 0; j < i; j++)
                pthread_join(threads[j], NULL);
            return -1;
        }
    }
    int32_t done = 0;
    for (; done < publishes; done++) {
        if (done % 500 == 0)
            fprintf(stderr, "publish_test: mode %d, publish %d\n", (int)mode, (int)done);
        // As CoreCLR does for every writer: GetRWMapping, then ReleaseRWMapping.
        if (R_FAILED(jitTransitionToWritable(target)) || !Publish(target, offset, size))
            break;
    }
    g_stop = 1;
    for (int i = 0; i < WORKERS; i++)
        pthread_join(threads[i], NULL);
    fprintf(stderr, "publish_test: mode %d done, %d publishes, worker calls %llu %llu %llu\n", (int)mode, (int)done,
            (unsigned long long)g_calls[0], (unsigned long long)g_calls[1], (unsigned long long)g_calls[2]);
    return done;
}
