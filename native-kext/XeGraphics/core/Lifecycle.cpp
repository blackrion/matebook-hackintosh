// SPDX-License-Identifier: MIT
#include "Lifecycle.hpp"
#include "../../XeMTLDriver/Segment.h"

namespace xe {
bool Graphics::start(const Boot &b) {
    Firmware fw;
    if (awake || !b.lrcGGTT || (b.lrcGGTT & 4095) ||
        !parseFirmware(b.css, b.bytes, false, fw) || fw.version != 0x463500 ||
        !wake.acquire(0)) return false;
    awake = true;
    safe = b.safeToFree;
    quiesce = b.quiesce;
    context = b.context;
    if (b.ct) guc.attach(physical);
    if (uploadGuC(io, b.css, b.bytes, b.firmwareGGTT) &&
        (!b.ct || (quiesce && physical.enable(io, b.ct, b.ctGGTT))) &&
        (!b.computeGGTT || (b.ct && b.computeGGTT != b.lrcGGTT))) {
        // Serialize the two enable ACKs before handing RX to the IRQ workloop.
        if (b.computeGGTT) {
            compute.attach(physical);
            if (!compute.registerLRC(2,b.computeGGTT,4) || !compute.enable(1000000)) {
                stop();
                return false;
            }
            for (unsigned i=0; i<10000 && compute.state()==GuCTransport::enabling; ++i) {
                if (compute.receive()) break;
                io.delayUS(10);
            }
            if (compute.state()!=GuCTransport::ready) { stop(); return false; }
        }
        if (guc.registerLRC(1, b.lrcGGTT, 0) && guc.enable(1000000)) return true;
    }
    stop();
    return false;
}

bool Graphics::stop() {
    if (!awake) return !safe || safe(context);
    if (quiesce) quiesce(context);
    compute.reset();
    guc.reset();
    awake = false;
    return wake.release(0) && (!safe || safe(context));
}

bool AddressSpace::bind(uint64_t address, uint64_t backing, uint32_t bytes, uint32_t &id) {
    id = 0;
    if (handle || !address || !backing || !bytes || bytes % PPGTT::page ||
        address % PPGTT::large || backing % PPGTT::large ||
        bytes > 32u*1024*1024 || address > PPGTT::limit-bytes ||
        backing > PPGTT::limit-bytes) return false;
    va = address;
    while (size < bytes) {
        unsigned chunk = bytes-size >= PPGTT::large ? PPGTT::large : PPGTT::page;
        if (!pt.map(va+size, backing+size, chunk)) {
            unbind();
            return false;
        }
        size += chunk;
    }
    if (!session.externalMethod(6, 0, 0, handle)) {
        unbind();
        return false;
    }
    id = uint32_t(handle);
    return true;
}

bool AddressSpace::importPages(uint64_t address, uint32_t bytes, void *d,
                               uint64_t (*page)(void *, unsigned), uint32_t &id) {
    id = 0;
    if (handle || !d || !page || !address || !bytes || bytes > 32u*1024*1024 ||
        (address|bytes) % PPGTT::page || address > PPGTT::limit-bytes) return false;
    va = address;
    while (size < bytes) {
        auto pa = page(d, size);
        if (!pa || !pt.map(va+size, pa, PPGTT::page)) { unbind(); return false; }
        size += PPGTT::page;
    }
    if (!session.externalMethod(6, 0, 0, handle)) { unbind(); return false; }
    id = uint32_t(handle);
    return true;
}

bool AddressSpace::unbind() {
    while (size) {
        unsigned chunk = (pt.entry(va+size-PPGTT::page) & (1u<<8)) ? PPGTT::large : PPGTT::page;
        if (!pt.unmap(va+size-chunk, chunk)) return false;
        size -= chunk;
    }
    va = handle = 0;
    return true;
}

bool AddressSpace::remove(uint32_t id) {
    uint64_t ignored;
    return !pending && handle == id && session.externalMethod(6, 1, id, ignored) && unbind();
}

bool AddressSpace::createShmem(uint32_t bytes) {
    if (shmem >= 2 || !session.isOpen(6) || bytes != PPGTT::page) return false;
    ++shmem;
    return true;
}

bool AddressSpace::destroyShmem() {
    if (!shmem || pending) return false;
    --shmem;
    return true;
}

bool AddressSpace::notify() {
    if (!session.isOpen(8) || notification) return false;
    notification = true;
    return true;
}

// The caller resolves both IDs in the submitting task, never in another
// client's namespace. Snapshot once before consulting any resource handle.
bool AddressSpace::submitPages(Graphics &device, const void *args, unsigned bytes, SubmissionPage a,
                               SubmissionPage b, uint64_t deadline) {
    XeSegment segment;
    return xeSnapshotSubmit(args, bytes, a.id, b.id, a.data, a.bytes, b.data, b.bytes, &segment) &&
           submit(device, &segment, sizeof(segment), deadline);
}

bool AddressSpace::submit(Graphics &device, const void *data, unsigned bytes, uint64_t deadline) {
    if (!device.ready() || !device.nextToken || !notification || shmem != 2 || !handle || pending || !deadline ||
        xeParseSegment(data, bytes) != handle ||
        !session.externalMethod(8, 1, handle, pending)) return false;
    token = device.nextToken++;
    if (device.guc.schedule(token, deadline)) return true;
    session.complete(pending);
    pending = 0;
    return false;
}

bool AddressSpace::submitPrepared(Graphics &device, uint32_t id, void *ctx, Stage stage) {
    if (!stage || !device.ready() || !device.nextToken || !id || id != handle || pending ||
        (!session.isOpen(8) && !session.open(8)) ||
        !session.externalMethod(8, 1, id, pending)) return false;
    token = device.nextToken++;
    auto deadline = stage(ctx, pt.root(), token);
    if (deadline && device.guc.schedule(token, deadline)) return true;
    // A staged LRC tail must not be consumed after its pages are unpinned.
    if (deadline) device.stop();
    session.complete(pending);
    pending = 0;
    return false;
}

bool AddressSpace::complete(Graphics &device, uint64_t fence) {
    if (!pending || fence != token || !device.guc.retire(fence) || !session.complete(pending))
        return false;
    pending = 0;
    return true;
}

bool AddressSpace::close(Graphics &device) {
    if (pending) {
        if (device.quiesce) {
            if (!device.stop()) return false;
        } else device.guc.reset();
    }
    session.close();
    pending = 0;
    shmem = 0;
    notification = false;
    return unbind();
}
}
