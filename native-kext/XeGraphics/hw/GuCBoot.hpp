// SPDX-License-Identifier: MIT
#pragma once
#include "MTL.hpp"
#include "Diag.hpp"
#include "../../XeFramebuffer/core/DptPool.hpp"
#include "../../XeFramebuffer/hw/GOP.hpp"
namespace xe::mtl {
// Serialized exclusive lease. The caller retains the scanout until a different
// surface is live. Owner drops CSS/CT before release of the remaining slots.
// Stamp page cache line 0 belongs to Family2. Line 1 is the RCS token.
class GuCBoot {
    Window window{};
    XeMMIO io{};
    Allocator memory{};
    Block blocks[Count]{};
    DptPool dynamic;
    bool leased=false;
    unsigned surfaces=0;
    uint32_t priv=0, upload=0, tails[3]{};
    uint64_t root=0;
    uint8_t revision=0;
    bool active=false, unsafe=false;
    GuCPhysCT mediaCT, *primary=nullptr;
    Forcewake powerWake{io};
    bool mediaActive=false;
    GOP original{};
    GOPMemory backing{};
    uint64_t originalPte=0;
    uint32_t color=0;
    XeMMIO mediaIO();
    bool loadMedia();
    bool stopMedia();
    bool reserve(Slot, unsigned);
    bool prepare(uint64_t);
public:
    Contexts clients;
    GraphicsDiag *diag=nullptr;
#ifdef KERNEL
    IORegistryEntry *service=nullptr, *nub=nullptr;
#endif
    void checkpoint(Diagnostic::Step step) {
        if (!diag) return;
        diag->mark(step);
#ifdef KERNEL
        if (service) Diagnostic::publish(*diag,service,nub);
#endif
    }
    GuCBoot() = default;
    GuCBoot(const GuCBoot &)=delete;
    bool acquire(XeMMIO, Allocator, Window, Block pixels, const uint8_t *, unsigned, uint8_t, Boot &);
    bool power(PowerLease &);
    bool protect(const GOP &, GOPMemory, uint64_t);
    bool handBack();
    bool mediaIRQ() const { return mediaActive && mediaCT.drained(); }
    bool pin(Block, uint32_t);
    void unpin(Block, uint32_t);
    bool stop();
    bool release();
    // Explicit retry only after the owner re-establishes exclusive control.
    bool retryStop() {
        if (!unsafe || !active) return false;
        unsafe=false;
        return stop();
    }
    bool quarantined() const { return unsafe; }
    bool addSurface(Block pixels);
    // Exclusive conversion after the boot scanout has been handed back.
    // The owner has drained all static users before calling this method.
    DptPool *leaseSurfaces() {
        if (unsafe || leased || !active || surfaces!=DptPool::capacity || !original.strideBlocks() ||
            !handBack() || !dynamic.attach(blocks[DPT].cpu,unsigned(blocks[DPT].length),
                                          window.address(DPT))) return nullptr;
        leased=true;
        return &dynamic;
    }
    uint32_t linearScanout() const { return scanout() ? window.address(Linear) : 0; }
    uint32_t scanout(unsigned index=0) const {
        return active && !unsafe && !leased && index<surfaces ? window.address(DPT)+index*65536 : 0;
    }
    Block stamps() const { return blocks[StampPage]; }
    uint64_t stage(uint64_t pml4,uint64_t token,Recovery::Engine engine=Recovery::RCS0);
    static constexpr unsigned tokenOffset(Recovery::Engine e) {
        return e==Recovery::RCS0 ? 64 : 256+64*(unsigned(e)-1);
    }
};
}
