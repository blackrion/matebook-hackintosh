// SPDX-License-Identifier: MIT
// clang++ -std=c++17 -pthread -I. tests/uma_authority_test.cpp
// Exercise the production registry and ioctl with a counted IOKit boundary.
#include <algorithm>
#include <atomic>
#include <cassert>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>
#include "uapi/drm.h"
#include "uapi/intelxe_drm.h"
#include "uapi/intelxe_surfvram_kabi.h"
#include "xe_bcs_gen125.h"
#include "xe_uma_authority.hpp"
using Request = drm_intelxe_surface_v3;
static_assert(IOCPARM_LEN(DRM_IOCTL_INTELXE_SURFACE_V3) == 128);
static_assert(DRM_INTELXE_SURFACE_V3 != DRM_INTELXE_OBJ_INFO);
static_assert(DRM_IOCTL_INTELXE_SURFACE_V3 != DRM_IOCTL_INTELXE_SURFACE_VRAM2);
static std::mutex lock;
static auto *gSVLock = &lock;
static thread_local bool held;
static thread_local bool surfHeld;
static void IOLockLock(std::mutex *l) {
    assert(!held && (l == gSVLock || !surfHeld)); l->lock();
    (l == gSVLock ? held : surfHeld) = true;
}
static void IOLockUnlock(std::mutex *l) {
    assert(l == gSVLock ? held : surfHeld && !held);
    (l == gSVLock ? held : surfHeld) = false; l->unlock();
}
static std::atomic<int> allocations, wires, maps, retains, owners, hostLeases;
enum Fault { None, Handle, Prepare, Map, Copyout, Family };
static Fault fault;
static void *IOMallocZero(size_t n) {
    assert(!held);
    if (fault == Handle) return nullptr;
    ++allocations; return calloc(1, n);
}
static void IOFree(void *p, size_t) { assert(!held && p); free(p); --allocations; }
using IOByteCount = uint64_t;
using IOReturn = int;
constexpr int kIOMemoryMapperNone = 0, kIODirectionInOut = 3, kIOReturnSuccess = 0;
struct IOMemoryDescriptor {
    uint64_t base = 4096;
    int prepare(int) { assert(!held); if (fault == Prepare) return EIO; ++wires; return 0; }
    void retain() { assert(!held); ++retains; }
    uint64_t getPhysicalSegment(uint64_t off, IOByteCount *len, int) { assert(!held); *len = 4096; return base + off; }
} pages;
struct OSSymbol {
    const char *name;
    static const OSSymbol *withCString(const char *s) {
        static OSSymbol get{"intelxeSurfAcquireV2"}, put{"intelxeSurfReleaseV2"}, end{"intelxeSurfHostEndV2"}, other{""};
        if (s && !strcmp(s, get.name)) return &get;
        if (s && !strcmp(s, put.name)) return &put;
        if (s && !strcmp(s, end.name)) return &end;
        return &other;
    }
    void release() const {}
};
struct IOService {
    bool up = true;
    int callPlatformFunction(const OSSymbol *fn, bool, IntelXeSurfV2 *p, void *p2, void *, void *) {
        assert(!held);
        if (fn && fn->name && !strcmp(fn->name, "intelxeSurfHostEndV2")) { --hostLeases; return 0; }
        if (p->owner) { --owners; --retains; if (!p2) --hostLeases; return 0; }
        if (fault == Family) return EBUSY;
        p->descriptor = &pages; p->owner = this; ++owners; ++retains; ++hostLeases; return 0;
    }
} service, *gDev = &service;
static auto svAccel() { return gDev; }
struct { bool isDgfx; } platform, *gXePlat = &platform;
static bool dispMtl() { return !platform.isDgfx; }
static bool svAvailable() { return true; }
static int svMode() { return 2; }
static bool gSuspended, gWedged, completed;
static int gSurfVramMb = 32;
static uint64_t gSVBytes;
static std::mutex surfLock;
static auto *gSurfLock = &surfLock;
static void wakeAll() { assert(!held); }
static void wakeSurface() { assert(!held && !surfHeld); }
using thread_t = void *;
static thread_local int task;
static void *current_task() { return &task; }
static void *current_thread() { return &task; }
struct XeClientState { void *task = current_task(); char name[24] = "test"; };
struct XeFence { uint64_t point; uint32_t slot, gen, seqno; };
static bool hwDone(const XeFence &f) { return completed && f.seqno == 12; }
struct XeBo {
    enum { IOSURFACE_HOST = 1 } kind;
    uint32_t refs, caching;
    uint64_t size;
    bool noMove, noComp, surfCharged;
    XeFence clear;
    IOMemoryDescriptor *user;
    struct { bool mapped; bool map(IOMemoryDescriptor *) {
        assert(!held); if (fault == Map) return false; ++maps; mapped = true; return true;
    } } dma;
};
static constexpr auto DRM_XE_GEM_CPU_CACHING_WB = 1;
static void boGet(XeBo *b) { __atomic_add_fetch(&b->refs, 1, __ATOMIC_RELAXED); }
static void boPut(XeBo *b);
static int putUser(uint64_t ptr, void *src, size_t n) {
    assert(!held); if (fault == Copyout) return EFAULT;
    memcpy(reinterpret_cast<void *>(ptr), src, n); return 0;
}
#include "xe_uma_registry.inc"
static struct Surf { XeBcs::Imports imports; } entry, *gSurf = &entry;
static constexpr unsigned kUmaTickets = 16;
static UmaAnchor anchors[kUmaTickets], *gUmaAnchors = anchors;
static Surf *surfGet(uint32_t sid, bool create) {
    assert(surfHeld && held && !create);
    return sid == 67 ? gSurf : nullptr;
}
#include "xe_uma_ioctl.inc"
static void boPut(XeBo *b) {
    assert(!held);
    if (__atomic_sub_fetch(&b->refs, 1, __ATOMIC_ACQ_REL) || !umaLastPut(b)) return;
    if (b->surfCharged) __atomic_sub_fetch(&gSVBytes, b->size, __ATOMIC_RELAXED);
    if (b->dma.mapped) --maps;
    if (b->user) { --wires; --retains; }
    IOFree(b, sizeof(*b));
}
static void clean() {
    assert(!allocations && !maps && !wires && !retains && !owners && !hostLeases && !gSVBytes && !gUmaHosts && !gUmaEntries);
}
static Request query() {
    Request q = {};
    q.version = 3; q.bytes = sizeof(q); q.sid = 67; q.layout = XE_V3_LINEAR_HOST; q.flags = XE_V3_CONTROLLED;
    q.size = 1u << 20; q.width = q.height = 512; q.pitch = q.linear_pitch = 2048; q.cpp = 4; q.point = 0x800000;
    return q;
}
static int call(XeClientState &c, Request &q, unsigned op) {
    Request in = q; in.op = op;
    return umaIoctl(&c, in, reinterpret_cast<uintptr_t>(&q));
}
static XeBo *bind(Request &q) {
    XeBo *b = nullptr;
    assert(!umaMatchPages(0x800000, q.size, &pages, &b, &q) && b && b->kind == XeBo::IOSURFACE_HOST);
    umaBindResult(&q, b, &q, 0x100000);
    return b;
}
static UmaAnchor imported(XeClientState &c, Request q, bool write) {
    UmaAnchor a = {}; a.sid = q.sid;
    IOLockLock(gSVLock);
    assert(!umaImport(&c, q.sid, write, a.key));
    IOLockUnlock(gSVLock);
    assert(a.key.lease == q.lease);
    return a;
}
static void race() {
    std::atomic<int> ready{0}, ok{0};
    auto run = [&] {
        XeClientState client;
        auto q = query();
        int err = call(client, q, XE_V3_QUERY);
        assert(!err || err == EBUSY);
        if (!err) ++ok;
        ++ready;
        while (ready != 2) std::this_thread::yield();
        assert(maps == 1 && wires == 1);
        if (!err) assert(!call(client, q, XE_V3_RELEASE));
    };
    std::thread a(run), b(run); a.join(); b.join(); assert(ok >= 1); clean();
}
int main() {
    XeClientState c, peer;
    auto q = query();
    assert(call(c, q, XE_V3_QUERY) == EOPNOTSUPP);
    gUmaHostAuthority = 1;
    race();
    { UmaLegacyClaim t4; assert(!t4.begin(q.sid, q.size)); assert(call(c, q, XE_V3_QUERY) == EEXIST); }
    clean();
    for (auto stage : {Handle, Family, Prepare, Map, Copyout}) {
        fault = stage; assert(call(c, q, XE_V3_QUERY)); fault = None; clean();
    }
    for (int i = 0; i < 7; ++i) {
        auto bad = q;
        switch (i) {
            case 0: ++bad.reserved[1]; break; case 1: ++bad.plane; break; case 2: bad.modifier = XeBcs::tile4; break;
            case 3: --bad.size; break; case 4: bad.width = ~0u; break; case 5: bad.flags = 0; break; case 6: --bad.bytes;
        }
        assert(call(c, bad, XE_V3_QUERY) == EINVAL);
    }
    assert(XeUma::geometry(513,259,2112,548864,0,0,4));
    assert(!XeUma::geometry(513,259,2112,544768,0,0,4));
    assert(!XeUma::geometry(513,259,2112,548864,0,4096,4));
    assert(!XeUma::geometry(~0ull,259,~0ull,4096,0,0,4));
    assert(!call(c, q, XE_V3_QUERY));
    assert(xeHostBusyV2(q.sid));
    { UmaLegacyClaim t4; assert(t4.begin(q.sid, q.size) == EBUSY); }
    auto other = query(); assert(!call(peer, other, XE_V3_QUERY));
    assert(other.instance == q.instance && other.handle != q.handle && maps == 1);
    IOMemoryDescriptor wrong{8192}; XeBo *mismatch = nullptr;
    assert(umaMatchPages(0x800000, q.size, &wrong, &mismatch, &q) == EINVAL && !mismatch);
    // M2: an unapplied op, a failed bind and a cancelled queued op prove nothing.
    for (int op : {1, 2}) {
        XeBo *pending = nullptr;
        assert(!umaMatchPages(0x800000, q.size, &pages, &pending, &op) && pending);
        assert(call(peer, other, XE_V3_QUERY) == ENXIO && call(c, q, XE_V3_QUERY) == ENXIO);
        umaBindResult(&op, pending, nullptr, 0);
        umaBindResult(&op, pending, &other, 0x100000);
        assert(call(peer, other, XE_V3_ACQUIRE_READ) == ENXIO);
        boPut(pending);
    }
    auto *same = bind(other);
    assert(!call(peer, other, XE_V3_QUERY) && call(c, q, XE_V3_QUERY) == ENXIO);
    auto *bo = bind(q); assert(same == bo); boPut(same);
    umaRevokeRange(&q, 0x200000, 4096); assert(!call(c, q, XE_V3_QUERY));
    umaRevokeRange(&q, 0x101000, 4096);
    assert(call(c, q, XE_V3_QUERY) == ENXIO && !call(peer, other, XE_V3_QUERY));
    boPut(bind(q)); umaRevokeRange(&q, 0, 0);
    assert(call(c, q, XE_V3_ACQUIRE_WRITE) == ENXIO); boPut(bind(q));
    const auto handle = q.handle;
    assert(!call(c, q, XE_V3_QUERY) && q.handle == handle && maps == 1);
    fault = Copyout; assert(call(c, q, XE_V3_QUERY) == EFAULT); fault = None;
    auto stale = q; ++stale.layout_epoch;
    assert(call(c, stale, XE_V3_ACQUIRE_READ) == ESTALE);
    assert(call(peer, q, XE_V3_ACQUIRE_READ) == ESTALE);
    fault = Copyout; assert(call(c, q, XE_V3_ACQUIRE_WRITE) == EFAULT); fault = None;
    assert(!call(c, q, XE_V3_ACQUIRE_WRITE));
    // H3: first IMPORT succeeded, second SID failed. ABORT races claim-before-freeze.
    auto old = imported(c, q, true);
    uint32_t count = 0;
    for (unsigned i = 0; i < 4; ++i) {
        auto *t = entry.imports.add(&peer, &count, 1, true, count);
        t->point = i + 1; anchors[i] = {t, old.key, t->point, q.sid, nullptr};
    }
    ++anchors[1].key.instance; ++anchors[2].key.epoch; ++anchors[3].key.lease;
    auto &first = entry.imports.tickets[0];
    assert(first.claim(&peer, &count, 5, &peer));
    assert(call(c, q, XE_V3_ABORT) == EBUSY && count == 4 && first.owner == &peer);
    assert(first.unclaim() && !call(c, q, XE_V3_ABORT));
    assert(count == 3 && entry.imports.inFlightImports == 3 && !first.claim(&peer, &count, 6, &peer));
    entry.imports.release(&peer, nullptr, 0); assert(!count);
    assert(!call(c, q, XE_V3_ACQUIRE_WRITE));
    old = imported(c, q, true); assert(umaFreeze(&old, &c));
    umaSubmitted(&old, &c, nullptr); // failed EXEC
    assert(!call(c, q, XE_V3_ABORT));
    std::vector<uint32_t> pixels(262144);
    unsigned seed = 1;
    XeFence f{0,1,7,12};
    for (uint32_t color : {0xff00ff00u, 0xffff0000u, 0xff0000ffu}) {
        assert(!call(c, q, XE_V3_ACQUIRE_WRITE));
        assert(!umaFreeze(&old, &c));
        auto a = imported(c, q, true);
        assert(umaFreeze(&a, &c));
        assert(call(c, q, XE_V3_ABORT) == EBUSY);
        completed = false; umaSubmitted(&a, &c, &f);
        const unsigned earlySeed = ++seed;
        assert(call(peer, other, XE_V3_ACQUIRE_READ) == EBUSY);
        assert(call(peer, other, XE_V3_ACQUIRE_WRITE) == EBUSY);
        assert(call(c, q, XE_V3_PUBLISH) == EAGAIN);
        assert(!XeUma::acquire(gUmaEntries->state, gUmaEntries->live, q.instance, q.layout_epoch, 33, XeUma::PAGE_OFF));
        std::fill(pixels.begin(), pixels.end(), color);
        // H1: neither another generation nor an unproven tail can release a lease.
        umaRetireProofs({1,8,30}); umaRetireProofs({2,7,12}); umaRetireProofs({1,7,11});
        assert(call(c, q, XE_V3_PUBLISH) == EAGAIN);
        umaRetireProofs({1,7,12}); umaRetireProofs({1,9,0});
        assert(!hwDone(f));
        auto duplicate = q;
        assert(!call(c, q, XE_V3_PUBLISH));
        assert(call(c, duplicate, XE_V3_PUBLISH) == ESTALE);
        assert(!call(peer, other, XE_V3_ACQUIRE_READ));
        assert(other.content_epoch == q.content_epoch && seed == earlySeed);
        assert(std::count(pixels.begin(), pixels.end(), color) == 262144);
        assert(!call(peer, other, XE_V3_ABORT));
    }
    // A subsequent live queue still uses its hardware word, never the old saved bit.
    assert(!call(c, q, XE_V3_ACQUIRE_READ));
    auto direct = imported(c, q, false);
    assert(umaFreeze(&direct, &c)); umaSubmitted(&direct, &c, &f);
    assert(call(c, q, XE_V3_PUBLISH) == EAGAIN);
    completed = true; assert(!call(c, q, XE_V3_PUBLISH)); completed = false;
    // A blocked staging copy only commits when the exact old ticket still owns access.
    other.flags |= XE_V3_CPU;
    assert(!call(peer, other, XE_V3_ACQUIRE_WRITE));
    XeUma::Ticket cpuKey = {};
    assert(umaImport(&peer, other.sid, true, cpuKey) == EBUSY);
    assert(call(c, q, XE_V3_ACQUIRE_READ) == EBUSY);
    std::fill(pixels.begin(), pixels.end(), 0xff0000ffu);
    assert(!call(peer, other, XE_V3_PUBLISH));
    other.flags &= ~XE_V3_CPU;
    if (umaFreeze(&old, &c)) std::fill(pixels.begin(), pixels.end(), 0xffff0000u);
    assert(std::count(pixels.begin(), pixels.end(), 0xff0000ffu) == 262144);
    assert(!call(c, q, XE_V3_RELEASE)); assert(call(c, q, XE_V3_RELEASE) == ESTALE);
    assert(!call(peer, other, XE_V3_ACQUIRE_WRITE)); umaClose(&peer);
    assert(maps == 1 && wires == 1 && xeHostBusyV2(q.sid)); // unbound, deferred TLB reference
    boPut(bo); clean();
    // A view may close while its queued userptr is still wired. The eventual
    // success must not publish a proof to its replacement at the same address.
    auto pinned = query(); assert(!call(peer, pinned, XE_V3_QUERY));
    auto closing = query(); assert(!call(c, closing, XE_V3_QUERY));
    XeBo *delayed = nullptr;
    assert(!umaMatchPages(0x800000, closing.size, &pages, &delayed, &closing) && delayed);
    assert(!call(c, closing, XE_V3_RELEASE));
    auto replacement = query(); assert(!call(c, replacement, XE_V3_QUERY));
    umaBindResult(&closing, delayed, &c, 0x100000);
    assert(call(c, replacement, XE_V3_QUERY) == ENXIO && call(peer, pinned, XE_V3_QUERY) == ENXIO);
    assert(!call(c, replacement, XE_V3_RELEASE) && !call(peer, pinned, XE_V3_RELEASE));
    boPut(delayed); clean();
    auto reused = query(); assert(!call(c, reused, XE_V3_QUERY));
    assert(q.instance != reused.instance && call(c, q, XE_V3_ACQUIRE_READ) == ESTALE);
    bo = bind(reused);
    assert(!call(c, reused, XE_V3_ACQUIRE_WRITE));
    auto pending = imported(c, reused, true);
    assert(umaFreeze(&pending, &c));
    completed = false; umaSubmitted(&pending, &c, &f);
    umaClose(&c);
    assert(wires == 1 && maps == 1 && gUmaEntries->state.inFlight);
    umaRetireProofs({1,7,11}); assert(gUmaEntries->state.inFlight);
    umaRetireProofs({1,7,12}); assert(!gUmaEntries->state.inFlight);
    boPut(bo); clean();
    XeUmaAuthority a = {};
    assert(XeUma::claim(a,false,1,XeUma::LINEAR_HOST,4096,99) && XeUma::activate(a,99));
    assert(!XeUma::retire(a,true,false,false) && a.phase == XeUma::DRAINING);
    assert(!XeUma::retire(a,false,false,true) && a.phase == XeUma::ISOLATED);
    assert(!XeUma::retire(a,true,true,false));
    platform.isDgfx = true;
    assert(call(c, reused, XE_V3_QUERY) == ENOTSUP && !xeHostBusyV2(q.sid));
    assert(!XeUma::claim(a,true,1,XeUma::TILE4_SHARED,4096,100));
    assert(XeBcs::mode(true,2) == 2 && XeBcs::available(2001,true,false));
    clean();
    puts("uma_authority_test PASS (H1/H3/M2, three 262144-pixel frames, mocked IOKit/DMA)");
}
