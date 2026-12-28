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
    static constexpr uint32_t stride=64u<<20, preferred=0xfec00000-2*stride;
    static_assert(offset[Count]<=stride);
    static bool present(uint64_t p) { return (p&1) && !(p&0xffcfc00000000ffcull); }
    // Search has a fixed UC read budget. Reservation (no budget) always
    // recounts the entire span immediately before clearing it.
    bool sample(volatile uint64_t *p, uint32_t address, unsigned *budget=nullptr) {
        *this={address};
        uint64_t previous=0;
        for (unsigned i=0;i<pages;++i) {
            if (budget) {
                if (!*budget) return false;
                --*budget;
            }
            auto value=p[i];
            if (present(value)) {
                ++validPresent;
                if (budget) return false;
            }
            invalidHigh+=bool(value&0xffc0000000000000ull);
            changes+=i && value!=previous;
            previous=value;
        }
        return true;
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
        // xe_probe.cpp windowInit. Prefer the high guarded slot, then
        // disjoint lower slots. Never slide over the same occupied pages.
        unsigned budget=3*GsmScan::pages;
        for (uint64_t a=GsmScan::preferred; a>=0x400000 && budget;) {
            if (a+offset[Count]<=ggttTop && (a>=end || first>=a+offset[Count])) {
                auto p=memory.gsm+a/page;
                if (scan.sample(p,uint32_t(a),&budget) && scan.acceptable(*p,entry&GOPMemory::mask)) {
                    window={p,uint32_t(a),offset[Count]};
                    return true;
                }
            }
            if (a<GsmScan::stride) break;
            a-=GsmScan::stride;
        }
        return false;
    }
};
}
