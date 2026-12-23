// clang -fobjc-arc -O2 submit_trigger.m -o nvmtl-submit-probe
// Start without NVMTL_SUBMIT_TRACE_PATH. Post the printed key from another process.
#define NVMTL_SUBMIT_IMPLEMENTATION
#include "../../../nullmoth/plugin/NVMTLSubmitTrace.h"
#include <assert.h>

int main(void) {
    assert(!st_ring);
    printf("com.intelxe.nvmtl.submit_trace.%d\n", getpid());
    fflush(stdout);
    for (int i = 0; i < 500 && !st_ring; ++i) usleep(10000);
    assert(st_ring);
    // Wrap across the ring boundary. The display token is deliberately unrelated
    // to the submit sequence. Leave the next slot owned during close.
    for (uint64_t s = ST_CAP; s <= ST_CAP + 1; ++s) {
        NVSubmitRecord *r = st_claim(s, 1);
        assert(r);
        r->p.cb = s + 100;
        r->p.producer_seq = s == ST_CAP ? 0 : 777;
        r->p.mark_ns = st_now();
        r->wait_start_ns = 1;
        r->wait_return_ns = s == ST_CAP ? 8900001 : 2;
        __atomic_store_n(&r->stamp, (s << 3) | 2, __ATOMIC_RELEASE);
        st_settle(s, 0);
    }
    NVSubmitRecord *busy = st_claim(ST_CAP + 2, 1);
    assert(busy);
    for (int i = 0; i < 600 && st_ring; ++i) usleep(10000);
    assert(!st_ring && !st_claim(ST_CAP + 3, 1));
    for (int i = 0; i < 200 && !st_readable(&st_once.records[ST_CAP - 1]); ++i) usleep(10000);
    assert(st_readable(&st_once.records[ST_CAP - 1]));
    __atomic_store_n(&busy->stamp, ((uint64_t)(ST_CAP + 2) << 3) | 1, __ATOMIC_RELEASE);
    assert(st_readable(&st_once.records[0]));
    assert(st_previous(&st_once.records[0]) == &st_once.records[ST_CAP - 1]);
    assert(!st_readable(busy));
    usleep(300000);
    return 0;
}
