// SPDX-License-Identifier: MIT
#include "Owner.hpp"
#ifdef KERNEL
#include <IOKit/IOBufferMemoryDescriptor.h>
inline void *operator new(size_t, void *p) noexcept { return p; }
#else
#include <new>
#endif
namespace xe {
static bool valid(Block b, unsigned bytes) {
    return b.ref && b.cpu && !(uintptr_t(b.cpu)&4095) && b.pa && !(b.pa&4095) &&
           b.pa <= PPGTT::limit-bytes && b.length >= bytes;
}
bool XeHardwareOwner::acquire(Allocator a, Boot image) {
    Firmware parsed{};
    if (mapped || !a.map || !a.unmap || !a.alloc || !a.drop || !a.pin || !a.unpin ||
        !image.css || !image.bytes || image.bytes > 16*1024*1024 || !image.firmwareGGTT ||
        (image.firmwareGGTT&4095) || !image.lrcGGTT || (image.lrcGGTT&4095) ||
        !parseFirmware(image.css, image.bytes, false, parsed) || parsed.version != 0x463500)
        return false;
    unsigned bytes = (image.bytes+4095)&~4095u;
    uint64_t end = uint64_t(image.firmwareGGTT)+bytes;
    if (end > (1ull<<32) || (image.lrcGGTT >= image.firmwareGGTT && image.lrcGGTT < end))
        return false;
    if (image.ct) return false;
    if (image.ctGGTT) {
        uint64_t start = image.ctGGTT, limit = start + sizeof(CTMemory);
        if (!image.quiesce || (start&4095) || limit > (1ull<<32) ||
            (start < end && limit > image.firmwareGGTT) ||
            (start <= image.lrcGGTT && limit > image.lrcGGTT)) return false;
    }
    ops = a;
    if (!ops.map(a.ctx, io)) return false;
    mapped = true;
    fw = a.alloc(a.ctx, bytes);
    if (valid(fw, bytes)) {
        pool = a.alloc(a.ctx, sizeof(AddressSpace));
        if (valid(pool, sizeof(AddressSpace)) &&
            (fw.pa+bytes <= pool.pa || pool.pa+sizeof(AddressSpace) <= fw.pa)) {
            __builtin_memset(fw.cpu, 0, bytes);
            __builtin_memcpy(fw.cpu, image.css, image.bytes);
            space = new(pool.cpu) AddressSpace(pool.pa);
            boot = image;
            boot.css = static_cast<const uint8_t *>(fw.cpu);
            if (space->tables() && a.pin(a.ctx, fw, image.firmwareGGTT)) {
                pinned = true;
                if (!image.ctGGTT) return true;
                ct = a.alloc(a.ctx, sizeof(CTMemory));
                if (valid(ct, sizeof(CTMemory)) &&
                    (ct.pa+sizeof(CTMemory) <= pool.pa || pool.pa+sizeof(AddressSpace) <= ct.pa) &&
                    (ct.pa+sizeof(CTMemory) <= fw.pa || fw.pa+bytes <= ct.pa) &&
                    a.pin(a.ctx, ct, image.ctGGTT)) {
                    ctPinned = true;
                    boot.ct = static_cast<CTMemory *>(ct.cpu);
                    if (!boot.prepare || boot.prepare(boot.context, pool.pa)) return true;
                }
            }
        }
    }
    release();
    return false;
}
void XeHardwareOwner::release() {
    // Quarantine the complete allocation set if DMA or scanout still owns it.
    if (boot.safeToFree && !boot.safeToFree(boot.context)) return;
    if (ctPinned) ops.unpin(ops.ctx, ct, boot.ctGGTT);
    ctPinned = false;
    if (pinned) ops.unpin(ops.ctx, fw, boot.firmwareGGTT);
    if (space) space->~AddressSpace();
    if (ct.ref) ops.drop(ops.ctx, ct);
    if (pool.ref) ops.drop(ops.ctx, pool);
    if (fw.ref) ops.drop(ops.ctx, fw);
    if (mapped) ops.unmap(ops.ctx);
    pinned = mapped = false;
    space = nullptr;
    fw = pool = ct = {};
    io = {};
    boot = {};
    ops = {};
}
#ifdef KERNEL
Allocator KernelMemory::allocator() {
    return {this, [](void *p, XeMMIO &io) {
        auto &m = *static_cast<KernelMemory *>(p);
        return m.bar.attach(m.provider, io);
    }, [](void *p) { static_cast<KernelMemory *>(p)->bar.detach(); },
    [](void *, unsigned size) -> Block {
        auto d = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,
            kIODirectionInOut | kIOMemoryPhysicallyContiguous, size, 0xfffffffff000ULL);
        if (!d) return {};
        IOByteCount length = 0;
        auto pa = d->getPhysicalSegment(0, &length);
        return {d, d->getBytesNoCopy(), pa, length};
    }, [](void *, Block b) { static_cast<IOBufferMemoryDescriptor *>(b.ref)->release(); },
    [](void *p, Block b, uint32_t addr) {
        auto &m = *static_cast<KernelMemory *>(p);
        return m.pin && m.unpin && m.pin(m.context, b, addr);
    }, [](void *p, Block b, uint32_t addr) {
        auto &m = *static_cast<KernelMemory *>(p);
        m.unpin(m.context, b, addr);
    }};
}
#endif
}
