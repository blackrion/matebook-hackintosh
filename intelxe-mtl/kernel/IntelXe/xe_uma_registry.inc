// SPDX-License-Identifier: MIT
// Included after the SurfVram registry. gSVLock protects both indexes. Registry
// links are weak. Views and VM bindings own BO references, including through
// deferred unbind/TLB retirement. An isolated entry retains its last reference.
#include "xe_uma_authority.hpp"
int gUmaHostAuthority;
struct UmaView {
    UmaView *next;
    XeClientState *client;
    uint64_t address;
    uint32_t handle;
    const void *pending, *mapped;
    uint64_t gpuAddress;
};
struct UmaEntry {
    UmaEntry *next;
    XeUmaAuthority state;
    XeUma::Ticket live;
    XeBo *bo;
    UmaView *views, *holder;
    thread_t acquiring;
    void *exec;
    XeFence proof;
    bool proofDone;
    bool hostLeased;
    uint32_t pitch, width, height, flags;
};
static UmaEntry *gUmaEntries;
static uint64_t gUmaSerial;
static uint32_t gUmaHandle, gUmaHosts;
static UmaEntry *umaFind(uint32_t sid) {
    for (auto *e = gUmaEntries; e; e = e->next) if (e->state.sid == sid) return e;
    return nullptr;
}
static void umaUnlink(UmaEntry *e) {
    for (auto **p = &gUmaEntries; *p; p = &(*p)->next) if (*p == e) {
        *p = e->next;
        if (e->state.layout == XeUma::LINEAR_HOST) __atomic_sub_fetch(&gUmaHosts, 1u, __ATOMIC_RELEASE);
        break;
    }
}
static bool umaReserve(UmaEntry *e, uint32_t sid, XeUma::Layout layout, uint64_t bytes) {
    if (umaFind(sid) || !XeUma::claim(e->state, gXePlat->isDgfx, sid, layout, bytes, ++gUmaSerial)) return false;
    e->next = gUmaEntries;
    gUmaEntries = e;
    if (layout == XeUma::LINEAR_HOST) __atomic_add_fetch(&gUmaHosts, 1u, __ATOMIC_RELEASE);
    return true;
}
// A legacy CREATE can synchronously enter xeSurfAdopt via NMX. Reserve
// before allocating the system BO, and unwind every early ioctl return.
struct UmaLegacyClaim {
    uint32_t sid = 0;
    uint64_t token = 0;
    int begin(uint32_t id, uint64_t bytes) {
        auto *fresh = static_cast<UmaEntry *>(IOMallocZero(sizeof(UmaEntry)));
        if (!fresh) return ENOMEM;
        IOLockLock(gSVLock);
        auto *e = umaFind(id);
        int err = 0;
        if (e) {
            if (e->state.layout != XeUma::TILE4_SHARED || e->state.phase != XeUma::ACTIVE) err = EBUSY;
        } else if (umaReserve(fresh, id, XeUma::TILE4_SHARED, bytes)) {
            sid = id; token = fresh->state.instance;
            fresh->acquiring = current_thread();
            fresh = nullptr;
        } else err = EBUSY;
        IOLockUnlock(gSVLock);
        if (fresh) IOFree(fresh, sizeof(*fresh));
        return err;
    }
    ~UmaLegacyClaim() {
        if (!token) return;
        IOLockLock(gSVLock);
        auto *e = umaFind(sid);
        if (e && e->state.instance == token && e->state.phase == XeUma::CLAIMING) umaUnlink(e);
        else e = nullptr;
        IOLockUnlock(gSVLock);
        if (e) IOFree(e, sizeof(*e));
    }
};
bool xeHostBusyV2(uint32_t sid) {
    if (!gSVLock || !__atomic_load_n(&gUmaHosts, __ATOMIC_ACQUIRE)) return false;
    IOLockLock(gSVLock);
    auto *e = umaFind(sid);
    bool busy = e && e->state.layout == XeUma::LINEAR_HOST;
    IOLockUnlock(gSVLock);
    return busy;
}
// Called only for final BO reference. A binding's reference cannot reach
// this point until the VM job and invalidation proofs have retired.
static bool hwDone(const XeFence &);
// A port may close before its job completes. Keep the lease exclusive until
// the real fence signals. Lost generations never count as completions.
static bool umaProofDone(UmaEntry *e) { return e->proofDone || hwDone(e->proof); }
static void umaReapOrphan(UmaEntry *e) {
    if (!e->holder && !e->exec && e->state.leases && (!e->state.inFlight || umaProofDone(e)))
        XeUma::finish(e->state, e->live, e->live, e->state.inFlight != 0, true);
}
// gSurfLock -> gSVLock, before slot reuse. Only the pre-ban hardware floor counts.
static void umaRetireProofs(XeBcs::BcsGeneration last) {
    if (!__atomic_load_n(&gUmaHosts, __ATOMIC_ACQUIRE)) return;
    IOLockLock(gSVLock);
    for (auto *e = gUmaEntries; e; e = e->next) {
        const auto &f = e->proof;
        if (!e->state.inFlight || !XeBcs::retireSurface({f.slot, f.gen, f.seqno}, last)) continue;
        e->proofDone = true;
        umaReapOrphan(e);
    }
    IOLockUnlock(gSVLock);
}
static bool umaLastPut(XeBo *bo) {
    IOLockLock(gSVLock);
    auto *e = gUmaEntries;
    while (e && e->bo != bo) e = e->next;
    if (e) umaReapOrphan(e);
    if (e && !XeUma::retire(e->state, true, true, true)) {
        boGet(bo); // quarantine, including failed or unproven submissions
        IOLockUnlock(gSVLock);
        return false;
    }
    uint32_t endSid = 0;
    if (e) {
        if (e->hostLeased) endSid = e->state.sid;
        umaUnlink(e);
    }
    IOLockUnlock(gSVLock);
    if (e) IOFree(e, sizeof(*e));
    if (endSid) {
        if (IOService *a = svAccel()) {
            if (const OSSymbol *end = OSSymbol::withCString("intelxeSurfHostEndV2")) {
                IntelXeSurfV2 p = {INTELXE_SV_KABI_V2, endSid, 0, 0, 0, 0, 0, 0, 0, nullptr, nullptr, nullptr};
                a->callPlatformFunction(end, false, &p, nullptr, nullptr, nullptr);
                end->release();
            }
        }
    }
    return true;
}
// The address only selects a candidate. Compare *wired physical pages* before
// substituting the retained IOSurface descriptor for ANV's userptr mapping.
// The op is an opaque identity, stable until synchronous return or bindJobFree.
// No view pointer escapes gSVLock. Dropping a view cancels its reservation.
static void umaBindResult(const void *op, XeBo *bo, const void *vm, uint64_t addr) {
    IOLockLock(gSVLock);
    for (auto *e = gUmaEntries; e; e = e->next) if (e->bo == bo)
        for (auto *v = e->views; v; v = v->next) if (v->pending == op) {
            v->pending = nullptr;
            v->mapped = vm;
            v->gpuAddress = addr;
        }
    IOLockUnlock(gSVLock);
}
static void umaRevokeRange(const void *vm, uint64_t addr, uint64_t bytes) {
    if (!__atomic_load_n(&gUmaHosts, __ATOMIC_ACQUIRE)) return;
    IOLockLock(gSVLock);
    for (auto *e = gUmaEntries; e; e = e->next)
        for (auto *v = e->views; v; v = v->next)
            if (v->mapped == vm && (!bytes || (addr < v->gpuAddress + e->state.allocationBytes && v->gpuAddress < addr + bytes)))
                v->mapped = nullptr;
    IOLockUnlock(gSVLock);
}
static int umaMatchPages(uint64_t addr, uint64_t bytes, IOMemoryDescriptor *md, XeBo **out, const void *op) {
    if (!__atomic_load_n(&gUmaHosts, __ATOMIC_ACQUIRE)) return 0;
    XeBo *bo = nullptr;
    int err = 0;
    IOLockLock(gSVLock);
    for (auto *e = gUmaEntries; e && !bo; e = e->next) {
        for (auto *v = e->views; v; v = v->next) {
            if (v->client->task != current_task() || v->address != addr) continue;
            if (v->pending || v->mapped || e->state.phase != XeUma::ACTIVE || bytes != e->state.allocationBytes) {
                err = EBUSY; continue;
            }
            v->pending = op;
            bo = e->bo;
            boGet(bo);
            break;
        }
    }
    IOLockUnlock(gSVLock);
    if (!bo) return err;
    for (uint64_t off = 0; off < bytes; off += 4096) {
        IOByteCount a = 0, b = 0;
        auto pa = md->getPhysicalSegment(off, &a, kIOMemoryMapperNone);
        auto pb = bo->user->getPhysicalSegment(off, &b, kIOMemoryMapperNone);
        if (!pa || pa != pb || a < 4096 || b < 4096) {
            umaBindResult(op, bo, nullptr, 0); boPut(bo); return EINVAL;
        }
    }
    *out = bo;
    return 0;
}
// Per-import metadata is saved separately from the BMG ticket type. These
// records are linked only while SurfExec owns the associated import.
struct UmaAnchor {
    XeBcs::Imports::Ticket *ticket;
    XeUma::Ticket key;
    uint64_t point;
    uint32_t sid;
    UmaAnchor *next;
};
static int umaImport(XeClientState *c, uint32_t sid, bool write, XeUma::Ticket &key) {
    auto *e = umaFind(sid); // gSVLock held
    if (!e) return 0;
    if (e->state.phase != XeUma::ACTIVE) return EBUSY;
    if (e->state.layout == XeUma::TILE4_SHARED) {
        key = {e->state.instance, e->state.layoutEpoch, 0, 0, 0};
        return 0;
    }
    if (e->state.flags || !e->holder || !e->holder->mapped || e->holder->client->task != c->task || e->acquiring != current_thread() ||
        e->state.inFlight || e->exec || e->live.access != (write ? XeUma::WRITE : XeUma::READ)) return EBUSY;
    key = e->live;
    return 0;
}
static bool umaFreeze(UmaAnchor *list, void *owner) {
    if (!list) return true;
    IOLockLock(gSVLock);
    bool ok = true;
    for (auto *p = list; p; p = p->next) {
        auto *e = umaFind(p->sid);
        if (!p->key.lease) {
            if (!e || e->state.instance != p->key.instance || e->state.layoutEpoch != p->key.epoch ||
                e->state.phase != XeUma::ACTIVE || e->state.layout != XeUma::TILE4_SHARED) { ok = false; break; }
            continue;
        }
        if (!e || !e->holder || !e->holder->mapped || e->exec || !XeUma::valid(e->state, e->live, p->key) || e->state.inFlight) { ok = false; break; }
        e->exec = owner;
    }
    IOLockUnlock(gSVLock);
    return ok;
}
static void umaSubmitted(UmaAnchor *list, void *owner, const XeFence *f) {
    if (!list) return;
    IOLockLock(gSVLock);
    for (auto *p = list; p; p = p->next) {
        auto *e = umaFind(p->sid);
        if (!e || e->exec != owner) continue;
        e->exec = nullptr;
        if (!f) continue;
        if (!XeUma::submit(e->state, e->live, p->key)) e->state.phase = XeUma::ISOLATED;
        else { e->proof = *f; e->proofDone = false; }
    }
    IOLockUnlock(gSVLock);
}
