// SPDX-License-Identifier: MIT
// V3 is opt-in for existing ANV clients. No client or registry lock across a
// family call, wiring, DMA, user copy, or final descriptor release.
static bool umaEnabled(XeClientState *c) {
    return dispMtl() && gUmaAnchors && gUmaHostAuthority == 1 && svAvailable() && svMode() > 0 && gSVLock &&
           !gSuspended && !gWedged && c->task == current_task() && strncmp(c->name, "WindowServer", sizeof(c->name));
}
static IOReturn umaFamily(IOService *a, const OSSymbol *fn, IntelXeSurfV2 &p, void *p2 = nullptr) {
    return a->callPlatformFunction(fn, false, &p, p2, nullptr, nullptr);
}
static int umaOpen(XeClientState *c, drm_intelxe_surface_v3 &q) {
    if (!umaEnabled(c) || !gDev->up) return EOPNOTSUPP;
    if (q.handle || q.instance || q.layout_epoch || q.content_epoch || q.lease || !q.point || (q.point & 4095) ||
        q.point > ~0ull - q.size || q.pitch != q.linear_pitch ||
        !XeUma::geometry(q.width, q.height, q.pitch, q.size, q.modifier, 0, q.cpp)) return EINVAL;
    auto *v = static_cast<UmaView *>(IOMallocZero(sizeof(UmaView)));
    auto *fresh = static_cast<UmaEntry *>(IOMallocZero(sizeof(UmaEntry)));
    IOService *a = svAccel();
    const OSSymbol *get = OSSymbol::withCString("intelxeSurfAcquireV2");
    const OSSymbol *put = OSSymbol::withCString("intelxeSurfReleaseV2");
    int err = !a || !get || !put || !v || !fresh ? ENOMEM : 0;
    bool create = false;
    UmaEntry *e = nullptr;
    XeBo *bo = nullptr;
    uint64_t token = 0;
    if (!err) {
        IOLockLock(gSVLock);
        e = umaFind(q.sid);
        if (e) {
            // An existing view pins the weak BO until this new reference is taken.
            if (e->state.layout == XeUma::TILE4_SHARED) err = EEXIST;
            else if (e->state.layout != XeUma::LINEAR_HOST || e->state.phase != XeUma::ACTIVE || !e->views ||
                e->state.allocationBytes != q.size || e->pitch != q.pitch || e->flags != q.flags ||
                e->width != q.width || e->height != q.height) err = EBUSY;
            else { bo = e->bo; boGet(bo); }
        } else {
            const uint64_t budget = (uint64_t)(gSurfVramMb > 0 ? gSurfVramMb : 0) << 20;
            if (q.size > budget || __atomic_load_n(&gSVBytes, __ATOMIC_RELAXED) > budget - q.size) err = ENOSPC;
            else if (!umaReserve(fresh, q.sid, XeUma::LINEAR_HOST, q.size)) err = EBUSY;
            else {
                create = true; e = fresh;
                __atomic_add_fetch(&gSVBytes, q.size, __ATOMIC_RELAXED);
                e->pitch = q.pitch; e->width = q.width; e->height = q.height; e->flags = q.flags;
            }
        }
        if (!err) token = e->state.instance;
        IOLockUnlock(gSVLock);
    }
    IntelXeSurfV2 p = {INTELXE_SV_KABI_V2, q.sid, 0, (q.flags & XE_V3_RGBA) ? 0x52474241u : 0x42475241u,
                       q.width, q.height, q.pitch, q.cpp, q.size, c->task, nullptr, nullptr};
    if (!err && umaFamily(a, get, p) != kIOReturnSuccess) err = ENOTSUP;
    auto *md = static_cast<IOMemoryDescriptor *>(p.descriptor);
    if (!err && (!md || !p.owner || (!create && bo->user != md))) err = ESTALE;
    if (!err && create) {
        bo = static_cast<XeBo *>(IOMallocZero(sizeof(XeBo)));
        if (!bo) err = ENOMEM;
        else {
            bo->refs = 1; bo->size = q.size; bo->kind = XeBo::IOSURFACE_HOST;
            bo->noMove = bo->noComp = true; bo->caching = DRM_XE_GEM_CPU_CACHING_WB;
            bo->clear = {0, ~0u, 0, 0};
            if (md->prepare(kIODirectionInOut) != kIOReturnSuccess) err = EIO;
            else {
                md->retain(); bo->user = md;
                if (!bo->dma.map(md)) err = ENOMEM;
            }
        }
    }
    if (token) {
        IOLockLock(gSVLock);
        if (!err && (!umaEnabled(c) || umaFind(q.sid) != e || e->state.instance != token ||
            (create ? !XeUma::activate(e->state, token) : e->state.phase != XeUma::ACTIVE))) err = EBUSY;
        if (!err) {
            if (create) { e->bo = bo; bo->surfCharged = true; e->hostLeased = true; fresh = nullptr; }
            v->client = c; v->address = q.point; v->handle = ++gUmaHandle;
            if (!v->handle) v->handle = ++gUmaHandle;
            v->next = e->views; e->views = v;
            q.point = 0; q.handle = v->handle; q.instance = token;
            q.layout_epoch = e->state.layoutEpoch; q.content_epoch = e->state.contentEpoch;
            v = nullptr; bo = nullptr;
        } else if (create) {
            umaUnlink(e);
            __atomic_sub_fetch(&gSVBytes, q.size, __ATOMIC_RELAXED);
        }
        IOLockUnlock(gSVLock);
    }
    if (p.owner) umaFamily(a, put, p, (create && !err) ? (void *)1 : nullptr);
    if (get) get->release();
    if (put) put->release();
    if (fresh) IOFree(fresh, sizeof(*fresh));
    if (v) IOFree(v, sizeof(*v));
    if (bo) boPut(bo);
    return err;
}
static void umaDetach(UmaEntry *e, UmaView **link) {
    auto *v = *link;
    *link = v->next;
    if (e->holder == v) {
        e->holder = nullptr; e->acquiring = nullptr;
        umaReapOrphan(e);
    }
}
static void umaClose(XeClientState *c) {
    if (!gSVLock || !__atomic_load_n(&gUmaHosts, __ATOMIC_ACQUIRE)) return;
    for (;;) {
        XeBo *bo = nullptr;
        UmaView *v = nullptr;
        IOLockLock(gSVLock);
        for (auto *e = gUmaEntries; e && !v; e = e->next)
            for (auto **p = &e->views; *p; p = &(*p)->next) if ((*p)->client == c) {
                bo = e->bo; v = *p; umaDetach(e, p); break;
            }
        IOLockUnlock(gSVLock);
        if (!v) break;
        IOFree(v, sizeof(*v)); boPut(bo);
    }
}
// gSurfLock -> gSVLock. A claim precedes freeze, so check the ticket owner
// even when e->exec is still null. Never disturb another lease on the timeline.
static bool umaCancelImports(const UmaEntry *e) {
    auto *s = gSurf && gUmaAnchors ? surfGet(e->state.sid, false) : nullptr;
    if (!s) return true;
    auto *anchors = gUmaAnchors + (s - gSurf) * kUmaTickets;
    for (auto &t : s->imports.tickets) {
        auto &a = anchors[&t - s->imports.tickets];
        if (!t.client || !t.point || a.ticket != &t || a.point != t.point || a.sid != e->state.sid ||
            !XeUma::valid(e->state, e->live, a.key)) continue;
        if (t.owner) return false;
        s->imports.drop(t);
        a = {};
    }
    return true;
}
static int umaAccess(XeClientState *c, drm_intelxe_surface_v3 &q) {
    if (q.point || !q.handle || !q.instance || !q.layout_epoch) return EINVAL;
    const bool cancel = q.op == XE_V3_ABORT && !(q.flags & XE_V3_CPU);
    if (cancel) IOLockLock(gSurfLock);
    IOLockLock(gSVLock);
    auto *e = umaFind(q.sid);
    int err = ESTALE;
    XeBo *drop = nullptr;
    UmaView *view = nullptr;
    const uint32_t cpu = q.flags & XE_V3_CPU;
    if (e && e->state.instance == q.instance && e->state.layoutEpoch == q.layout_epoch && e->flags == (q.flags & ~XE_V3_CPU) &&
        q.size == e->state.allocationBytes && q.width == e->width && q.height == e->height && q.cpp == 4 &&
        q.pitch == e->pitch && q.linear_pitch == e->pitch && !q.modifier) {
        auto **link = &e->views;
        while (*link && ((*link)->client != c || (*link)->handle != q.handle)) link = &(*link)->next;
        auto *v = *link;
        umaReapOrphan(e);
        if (v && q.op == XE_V3_QUERY && !q.lease) {
            // Idempotent SAME_HANDLE probe. No extra reference, and an ANV
            // mapping must already have proved all the descriptor pages.
            if (!v->mapped || e->state.phase != XeUma::ACTIVE) err = ENXIO;
            else { q.content_epoch = e->state.contentEpoch; err = 0; }
        } else if (v && q.op == XE_V3_RELEASE && !q.lease) {
            if (e->holder == v) err = EBUSY;
            else { drop = e->bo; view = v; umaDetach(e, link); err = 0; }
        } else if (v && !q.lease && (q.op == XE_V3_ACQUIRE_READ || q.op == XE_V3_ACQUIRE_WRITE)) {
            if (!cpu && !v->mapped) err = ENXIO;
            else if (!XeUma::acquire(e->state, e->live, q.instance, q.layout_epoch, ++gUmaSerial,
                     q.op == XE_V3_ACQUIRE_WRITE ? XeUma::WRITE : XeUma::READ)) err = EBUSY;
            else {
                e->state.flags = cpu;
                e->holder = v; e->acquiring = current_thread();
                q.lease = e->live.lease; q.content_epoch = e->live.content; err = 0;
            }
        } else if (v && e->holder == v && q.lease && q.lease == e->live.lease && q.content_epoch == e->live.content &&
                   (q.op == XE_V3_PUBLISH || q.op == XE_V3_ABORT)) {
            const bool publish = q.op == XE_V3_PUBLISH;
            if (e->exec || cpu != e->state.flags || (!cpu && publish != !!e->state.inFlight)) err = EBUSY;
            else if (cancel && !umaCancelImports(e)) err = EBUSY;
            else if (cpu && publish && !XeUma::submit(e->state, e->live, e->live)) err = ESTALE;
            else if (!cpu && publish && !umaProofDone(e)) err = EAGAIN;
            else if (XeUma::finish(e->state, e->live, e->live, publish, publish)) {
                e->holder = nullptr; e->acquiring = nullptr;
                q.content_epoch = e->state.contentEpoch; q.lease = 0; err = 0;
            }
        }
    }
    IOLockUnlock(gSVLock);
    if (cancel) { IOLockUnlock(gSurfLock); if (!err) wakeSurface(); }
    if (view) IOFree(view, sizeof(*view));
    if (drop) boPut(drop);
    return err;
}
static int umaIoctl(XeClientState *c, drm_intelxe_surface_v3 &q, uint64_t arg) {
    if (!gSVLock || !dispMtl() || c->task != current_task()) return ENOTSUP;
    if (q.version != 3 || q.bytes != sizeof(q) || q.op > XE_V3_RELEASE || q.reserved[0] || q.reserved[1] ||
        q.syncobj || !q.sid || q.plane || q.layout != XE_V3_LINEAR_HOST || (q.flags & ~(XE_V3_RGBA | XE_V3_CPU)) != XE_V3_CONTROLLED ||
        ((q.flags & XE_V3_CPU) && (q.op == XE_V3_QUERY || q.op == XE_V3_RELEASE))) return EINVAL;
    const bool create = q.op == XE_V3_QUERY && !q.handle;
    int err = create ? umaOpen(c, q) : umaAccess(c, q);
    if (err || !putUser(arg, &q, sizeof(q))) return err;
    if (create || q.op == XE_V3_ACQUIRE_READ || q.op == XE_V3_ACQUIRE_WRITE) {
        q.op = q.op == XE_V3_QUERY ? XE_V3_RELEASE : XE_V3_ABORT;
        umaAccess(c, q);
    }
    return EFAULT;
}
