#pragma once
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>
#include <stdint.h>
#include <stdlib.h>
#include <time.h>
#include <string.h>

// Offline reader: frame_timeline.py. One process per new file. Uptime raw
// uses mach_absolute_time, the same timebase as CACurrentMediaTime.
typedef struct { uint64_t serial, ns, cb, kind, sid, token, retries, status; } NVFrameEvent;
enum { FT_COMMIT=1, FT_PENDING, FT_SUBMIT_IN, FT_SUBMIT_OUT, FT_WAIT_IN, FT_WAIT_OUT,
       FT_FINISH, FT_ENQUEUE, FT_START, FT_END, FT_READY, FT_CALLBACK, FT_MARK_IN, FT_SUBMIT_BEGIN };
#define FT_CAP 65536u
static NVFrameEvent *ft_ring;
static uint64_t ft_next, ft_cb_next;
static __thread uint64_t ft_current;
__attribute__((constructor)) static void ft_init(void) {
    const char *path = getenv("NVMTL_FRAME_TRACE_PATH");
    if (!path || !*path) return;
    int fd = open(path, O_CREAT|O_EXCL|O_RDWR|O_CLOEXEC, 0600);
    if (fd < 0) return;
    size_t size = (FT_CAP+1)*sizeof(NVFrameEvent);
    if (!ftruncate(fd, size)) {
        void *p = mmap(NULL, size, PROT_READ|PROT_WRITE, MAP_SHARED, fd, 0);
        if (p != MAP_FAILED) {
            memset(p, 0, size);
            ft_ring = p;
            ft_ring[0] = (NVFrameEvent){1, FT_CAP, getpid()};
        }
    }
    close(fd);
}
static inline void ft_emit(uint64_t cb, unsigned kind, uint32_t sid, uint64_t token, unsigned retries, unsigned status) {
    if (!ft_ring) return;
    uint64_t now = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    uint64_t n = __atomic_add_fetch(&ft_next, 1, __ATOMIC_RELAXED);
    NVFrameEvent *e = &ft_ring[1+(n-1)%FT_CAP];
    // Never spin on a preempted producer or overwrite a newer generation.
    uint64_t old = __atomic_load_n(&e->serial, __ATOMIC_ACQUIRE);
    if (old >= n || !__atomic_compare_exchange_n(&e->serial, &old, UINT64_MAX, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) return;
    e->ns=now; e->cb=cb; e->kind=kind; e->sid=sid; e->token=token; e->retries=retries; e->status=status;
    __atomic_store_n(&e->serial, n, __ATOMIC_RELEASE);
}
#define FT_EVENT(id_, kind_) do { if (ft_ring) ft_emit((id_), (kind_), 0, 0, 0, 0); } while (0)
#define FT_POINT(kind_) FT_EVENT(ft_current, kind_)
#ifdef __OBJC__
#import <objc/runtime.h>
static uint64_t ft_id(id cb) {
    NSNumber *value = objc_getAssociatedObject(cb, &ft_cb_next);
    if (!value) {
        value = @(__atomic_add_fetch(&ft_cb_next, 1, __ATOMIC_RELAXED));
        objc_setAssociatedObject(cb, &ft_cb_next, value, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
    }
    return value.unsignedLongLongValue;
}
static inline void ft_restore(uint64_t *saved) { if (ft_ring) ft_current = *saved; }
#define FT_SCOPE() uint64_t ft_saved __attribute__((cleanup(ft_restore))) = ft_ring ? ft_current : 0; \
    if (ft_ring) ft_current = ft_id(self)
#endif
