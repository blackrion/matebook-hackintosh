// SPDX-License-Identifier: MIT
#pragma once
#include <pthread.h>
#include <stdint.h>

// probe() return contract:
//   1 : service present and Display 14 Tile4 capability active (cached 1 s)
//   0 : service present and capability explicitly disabled/withdrawn (cached 1 s)
//  -1 : service not yet matched / transient lookup miss (retried in 50 ms)
typedef struct {
    pthread_mutex_t lock;
    uint64_t next;
    int ready;
    int initialized;
} nvmtl_tile4_poll;

#define NVMTL_TILE4_POLL_INIT { PTHREAD_MUTEX_INITIALIZER, 0, 0, 0 }

static inline int nvmtl_tile4_refresh(nvmtl_tile4_poll *p, uint64_t now, int (*probe)(void))
{
    if (__atomic_load_n(&p->initialized, __ATOMIC_ACQUIRE) &&
        now < __atomic_load_n(&p->next, __ATOMIC_ACQUIRE)) {
        return __atomic_load_n(&p->ready, __ATOMIC_ACQUIRE);
    }
    pthread_mutex_lock(&p->lock);
    if (!__atomic_load_n(&p->initialized, __ATOMIC_RELAXED) ||
        now >= __atomic_load_n(&p->next, __ATOMIC_RELAXED)) {
        int r = probe();
        uint64_t ttl = 1000000000ull;
        if (r < 0) {
            ttl = 50000000ull;
            if (!p->initialized)
                __atomic_store_n(&p->ready, 0, __ATOMIC_RELEASE);
        } else {
            __atomic_store_n(&p->ready, r ? 1 : 0, __ATOMIC_RELEASE);
        }
        __atomic_store_n(&p->next, now + ttl, __ATOMIC_RELEASE);
        __atomic_store_n(&p->initialized, 1, __ATOMIC_RELEASE);
    }
    int ready = __atomic_load_n(&p->ready, __ATOMIC_RELAXED);
    pthread_mutex_unlock(&p->lock);
    return ready;
}
