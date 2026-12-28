// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
#ifdef KERNEL
#include <IOKit/IOLib.h>
#include <kern/clock.h>
class IOService;
class IOMemoryMap;
#endif

namespace xe {
struct XeMMIO {
    void *ctx;
    uint32_t (*load)(void *, uint32_t);
    void (*store)(void *, uint32_t, uint32_t);
    void (*delayUS)(unsigned);
    uint32_t read(uint32_t r) const { return load(ctx, r); }
    void write(uint32_t r, uint32_t v) const { store(ctx, r, v); }
    bool poll(uint32_t reg, uint32_t mask, uint32_t target, unsigned us) const;
};
// 7D55 IntelXe.cpp:4647 echoes the selected valid identity, including
// its vector, before the bank W1C. Only call for a classified owned source.
inline void acknowledgeIdentity(XeMMIO io,unsigned off,uint32_t identity) {
    io.write(0x190060+off,identity);
}
// Thread-context GT waits. Keep the quick ACK path and short identity
// handshake precise, then yield instead of burning seconds on UC loads.
struct WaitBudget {
    unsigned remaining;
    unsigned spin=100;
#ifdef KERNEL
    unsigned limit=remaining;
    uint64_t start=mach_absolute_time();
#endif
    bool next(XeMMIO io, unsigned quantum=1) {
        if (!remaining) return false;
        if (spin>=quantum && remaining>=quantum) {
            spin-=quantum;
            remaining-=quantum;
            io.delayUS(quantum);
            return true;
        }
#ifdef KERNEL
        uint64_t ns;
        absolutetime_to_nanoseconds(mach_absolute_time()-start,&ns);
        if (ns/1000>=limit) return false;
        IOSleep(1);
#else
        io.delayUS(remaining<1000 ? remaining:1000);
#endif
        remaining=remaining>1000 ? remaining-1000 : 0;
        return true;
    }
};
inline bool XeMMIO::poll(uint32_t r, uint32_t mask, uint32_t target, unsigned us) const {
    WaitBudget wait{us};
    for (;;) {
        uint32_t v = read(r);
        if (v == ~0u) return false;
        if ((v & mask) == target) return true;
        if (!wait.next(*this)) return false;
    }
}

#ifdef KERNEL
class Bar0 {
    IOMemoryMap *map = nullptr;
public:
    Bar0() = default;
    Bar0(const Bar0 &) = delete;
    Bar0 &operator=(const Bar0 &) = delete;
    ~Bar0();
    void detach();
    static bool matches(IOService *);
    volatile uint64_t *gsm() const;
    bool attach(IOService *, XeMMIO &);
};
#endif

// Serialized per GT. GT0 includes render. GT1 covers the media GT,
// individual engine domains require separate requests.
class Forcewake {
    XeMMIO io;
    unsigned refs[2]{};
    bool failed[2]{};
    bool drop(unsigned gt);
public:
    explicit Forcewake(XeMMIO mmio) : io(mmio) {}
    Forcewake(const Forcewake &) = delete;
    void bind(XeMMIO m) { io=m; }
    bool released() const { return !refs[0] && !refs[1] && !failed[0] && !failed[1]; }
    bool acquire(unsigned gt);
    bool release(unsigned gt);
};

struct Firmware { uint32_t offset, upload, rsa, version; };
struct Partition { uint32_t base, size; };
bool parseFirmware(const uint8_t *, uint32_t bytes, bool huc, Firmware &);
bool partition(uint32_t guc, uint32_t huc, uint32_t sizeReg, uint32_t offsetReg, Partition &);
// Caller owns forcewake and a pinned GGTT mapping of the exact CSS image.
// Requires reset, ADS, boot parameters and WOPCM already established.
bool uploadGuC(XeMMIO, const uint8_t *, uint32_t bytes, uint32_t ggtt);
}
