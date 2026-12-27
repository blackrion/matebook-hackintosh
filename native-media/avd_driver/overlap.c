// SPDX-License-Identifier: MIT
#include "transport.h"
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#define REQUIRE assert
#include "../xe_media/nv12.h"

static struct {
    xe_job *job;
    uint64_t start, queued, observed;
    unsigned pending;
} lane[3];
static atomic_uint ready, submitted;
static uint64_t snapshot;

static uint64_t now(void) { return clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW); }

static void *submit(void *arg) {
    unsigned i = *(unsigned *)arg;
    atomic_fetch_add(&ready, 1);
    while (atomic_load(&ready) != 3) {}
    lane[i].start = now();
    assert(xe_enqueue(lane[i].job));
    lane[i].queued = now();
    if (atomic_fetch_add(&submitted, 1) == 2) {
        snapshot = now();
        for (unsigned k = 0; k < 3; k++)
            lane[k].pending = xe_poll(lane[k].job, false) == 2;
        atomic_store(&submitted, 4);
    }
    while (atomic_load(&submitted) != 4) {}
    assert(xe_poll(lane[i].job, true) == 1);
    lane[i].observed = now();
    return NULL;
}

int main(int argc, char **argv) {
    assert(argc == 2 && !strcmp(argv[1], "--live"));
    xe_device *devices[3];
    for (unsigned i = 0; i < 3; i++) assert((devices[i] = xe_open()));
    unsigned hits = 0;
    for (unsigned r = 0; hits < 10 && r < 30; r++) {
        IOSurfaceRef s[3];
        pthread_t threads[3];
        unsigned ids[] = {0,1,2};
        unsigned scale = 1 + hits%2;
        size_t size = scale == 2 ? XE_P010_BYTES : XE_BYTES;
        unsigned tag = 0x400 + 4*r;
        ready = submitted = 0;
        for (unsigned i = 0; i < 3; i++) {
            s[i] = bi_planar(scale);
            assert(!IOSurfaceLock(s[i], 0, NULL));
            memset(IOSurfaceGetBaseAddress(s[i]), tag+i, size);
            assert(!IOSurfaceUnlock(s[i], 0, NULL));
            lane[i].job = xe_prepare(devices[i], i, tag, s[i], NULL);
            assert(lane[i].job);
        }
        for (unsigned i = 0; i < 3; i++) assert(!pthread_create(&threads[i], NULL, submit, &ids[i]));
        for (unsigned i = 0; i < 3; i++) assert(!pthread_join(threads[i], NULL));
        bool all = true;
        for (unsigned i = 0; i < 3; i++) {
            assert(xe_finish(lane[i].job));
            uint8_t expected[XE_P010_BYTES];
            memset(expected, tag+i, size);
            uint32_t y = 0x24365870u + tag+i;
            uint64_t uv = 0x9182736455463728ull + tag+i;
            memcpy(expected, &y, 4);
            memcpy(expected+4096*scale, &uv, 8);
            assert(!IOSurfaceLock(s[i], kIOSurfaceLockReadOnly, NULL));
            assert(!memcmp(expected, IOSurfaceGetBaseAddress(s[i]), size));
            assert(!IOSurfaceUnlock(s[i], kIOSurfaceLockReadOnly, NULL));
            CFRelease(s[i]);
            assert(lane[i].queued <= snapshot && snapshot <= lane[i].observed);
            all &= lane[i].pending;
            printf("%u %s %zu submit=%llu queued=%llu snapshot=%llu pending=%u observed=%llu\n",
                   r+1, i == 0 ? "VCS0" : i == 1 ? "VECS0" : "VCS1", size,
                   lane[i].start, lane[i].queued, snapshot, lane[i].pending, lane[i].observed);
        }
        hits += all;
    }
    for (unsigned i = 0; i < 3; i++) xe_close(devices[i]);
    printf("triple pending rounds=%u\n", hits);
    return hits != 10;
}
