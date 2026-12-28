// SPDX-License-Identifier: MIT
#pragma once
#include "MTL.hpp"
#include "../../XeFramebuffer/hw/GOP.hpp"

namespace xe::mtl {
// Only the exclusive PCI and display owners may use this cold-boot policy.
// The integrated GSM outside GOP can be uninitialized stolen DRAM.
struct GsmScan {
    static constexpr unsigned pages=offset[Count]/page;
    uint32_t base=0, validPresent=0, invalidHigh=0, changes=0;
    void count(uint64_t p, unsigned delta) {
        if ((p&1) && !(p&0xffcfc00000000ffcull)) validPresent+=delta;
        if (p&0xffc0000000000000ull) invalidHigh+=delta;
    }
    void sample(volatile uint64_t *p, uint32_t address) {
        *this={address};
        uint64_t previous=0;
        for (unsigned i=0;i<pages;++i) {
            auto value=p[i];
            count(value,1);
            changes+=i && value!=previous;
            previous=value;
        }
    }
    // Slide by 64 KiB without rescanning a ~40 MiB window for every candidate.
    // The final reservation always performs a fresh full scan.
    static constexpr unsigned step=65536;
    void advance(volatile uint64_t *p) {
        for (unsigned i=0;i<step/page;++i) {
            auto old=p[i], next=p[i+pages];
            count(old,-1u);
            count(next,1);
            changes-=old!=p[i+1];
            changes+=next!=p[i+pages-1];
        }
        base+=step;
    }
    bool acceptable(uint64_t firstPte,uint64_t gopDpa) const {
        // Even repeated *valid* mappings are not evidence of a scratch page.
        if (validPresent) return false;
        if (changes) return invalidHigh>pages/2;
        auto dpa=firstPte&GOPMemory::mask;
        return firstPte!=UINT64_MAX && (dpa<gopDpa || dpa>=gopDpa+GOP::bytes);
    }
};
struct Takeover {
    uint64_t first=0, end=0;
    Window window{};
    uint64_t entry=0;
    GsmScan scan{};
    bool choose(const GOP &g, const GOPMemory &memory, const XeMMIO &io) {
        if (window.gsm || !g.startup() || !GOP::fixedRefresh(io)) return false;
        entry=memory.first(g);
        if (!memory.present(g,entry,io)) return false;
        first=g.surface;
        end=first+GOP::bytes;
        uint64_t a=0x400000;
        while (a+offset[Count]<=ggttTop) {
            if (a<end && first<a+offset[Count]) {
                a=(end+GsmScan::step-1)&~uint64_t(GsmScan::step-1);
                continue;
            }
            auto p=memory.gsm+a/page;
            if (scan.base && scan.base+GsmScan::step==a) scan.advance(p-GsmScan::step/page);
            else scan.sample(p,uint32_t(a));
            if (scan.acceptable(*p,entry&GOPMemory::mask)) {
                window={p,uint32_t(a),offset[Count]};
                return true;
            }
            a+=GsmScan::step;
        }
        return false;
    }
};
}
