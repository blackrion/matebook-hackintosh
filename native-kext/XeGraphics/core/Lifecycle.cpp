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
    if (uploadGuC(io, b.css, b.bytes, b.firmwareGGTT) &&
        guc.registerLRC(1, b.lrcGGTT, 0) && guc.enable(1000000)) return true;
    stop();
    return false;
}

bool Graphics::stop() {
    if (!awake) return true;
    guc.reset();
    awake = false;
    return wake.release(0);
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

bool AddressSpace::unbind() {
    while (size) {
        unsigned chunk = size % PPGTT::large ? PPGTT::page : PPGTT::large;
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

bool AddressSpace::complete(Graphics &device, uint64_t fence) {
    if (!pending || fence != token || !device.guc.retire(fence) || !session.complete(pending))
        return false;
    pending = 0;
    return true;
}

bool AddressSpace::close(Graphics &device) {
    if (pending) device.guc.reset();
    session.close();
    pending = 0;
    shmem = 0;
    notification = false;
    return unbind();
}
}
