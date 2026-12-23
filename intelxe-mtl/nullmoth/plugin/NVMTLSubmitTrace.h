#pragma once
#include <stdint.h>

// Part-local recording state follows nvk_cmdbuf across sealing and worker handoff.
// The first marked output is representative. surface_count counts texture bindings.
typedef struct {
    uint64_t cb, queue, mark_ns, producer_seq;
    uint32_t part, parts, iosurface_id, surface_count, flags, encoders;
    uint32_t render_pass, draw, dispatch, copy, blit, width, height, format;
} NVSubmitProfile;
enum { ST_WAIT=1, ST_SIGNAL=2, ST_ISYNC=4, ST_SPARSE=8, ST_SCANOUT=16,
       ST_READBACK=32, ST_PUBLISH=64, ST_RECOVERED=128, ST_COPYOUT=256,
       ST_AHEAD=512, ST_CLEAR=1024, ST_FLUSH=2048, ST_FOLDED=4096 };

#ifdef NVMTL_SUBMIT_IMPLEMENTATION
#include <pthread.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>
#include <time.h>
#include <stdlib.h>
#include <string.h>

// One file per process. Read after capture. A busy generation is never stolen.
// stamp = submit_seq << 3 | phase (1 submitted, 2 waited, 3 settled).
#define ST_CAP 32768u
typedef struct {
    uint64_t stamp, tid, vk_cb, submit_begin_ns, vk_submit_end_ns, wait_start_ns, wait_return_ns, settled_ns;
    NVSubmitProfile p;
    int32_t result;
    uint32_t command_count;
    char who[64];
} NVSubmitRecord;
typedef struct {
    uint64_t version, capacity, pid, stride, latest, dropped, overwritten, reserved;
    NVSubmitRecord records[ST_CAP];
} NVSubmitRing;
static NVSubmitRing *st_active;
#define st_ring __atomic_load_n(&st_active, __ATOMIC_ACQUIRE)
#include "NVMTLSubmitTrigger.h"
__attribute__((constructor)) static void st_init(void) {
    const char *path = getenv("NVMTL_SUBMIT_TRACE_PATH");
    if (!path || !*path) { st_register_trigger(); return; }
    int fd = open(path, O_CREAT|O_EXCL|O_RDWR|O_CLOEXEC, 0600);
    if (fd < 0) return;
    if (!ftruncate(fd, sizeof(NVSubmitRing))) {
        void *map = mmap(NULL, sizeof(NVSubmitRing), PROT_READ|PROT_WRITE, MAP_SHARED, fd, 0);
        if (map != MAP_FAILED) {
            NVSubmitRing *ring = map;
            ring->version = 1; ring->capacity = ST_CAP;
            ring->pid = getpid(); ring->stride = sizeof(NVSubmitRecord);
            __atomic_store_n(&st_active, ring, __ATOMIC_RELEASE);
        }
    }
    close(fd);
}
static inline uint64_t st_now(void) { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW); }
static NVSubmitRecord *st_claim(uint64_t seq, unsigned phase) {
    NVSubmitRing *ring = st_ring;
    if (!ring) return NULL;
    NVSubmitRecord *r = &ring->records[(seq-1)%ST_CAP];
    uint64_t old = __atomic_load_n(&r->stamp, __ATOMIC_ACQUIRE);
    if ((phase == 1 ? (old >> 3) >= seq : old != ((seq << 3) | (phase-1))) ||
        !__atomic_compare_exchange_n(&r->stamp, &old, UINT64_MAX, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
        __atomic_fetch_add(&ring->dropped, 1, __ATOMIC_RELAXED);
        return NULL;
    }
    if (phase == 1 && old) __atomic_fetch_add(&ring->overwritten, 1, __ATOMIC_RELAXED);
    return r;
}
static void st_settle(uint64_t seq, int status) {
    NVSubmitRecord *r = st_claim(seq, 3);
    if (!r) return;
    r->settled_ns = st_now(); r->result = status;
    __atomic_store_n(&r->stamp, (seq << 3) | 3, __ATOMIC_RELEASE);
}
#define ST_CMD(cmd, field) (st_ring ? ((cmd)->profile.field++, (cmd)->cb) : (cmd)->cb)
#endif
