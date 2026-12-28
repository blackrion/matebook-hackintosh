// SPDX-License-Identifier: MIT
#pragma once
#include "MTL.hpp"
#include "../../XeFramebuffer/hw/GOP.hpp"

namespace xe::mtl {
// Call only after exclusive PCI open and agreement with the display owner.
// Never infer ownership from PTE contents. Nonzero entries veto placement.
// Reserve full pitch, including line padding, across the entire active height.
struct Takeover {
    uint64_t first=0, end=0;
    Window window{};
    bool choose(const GOP &g, volatile uint64_t *gsm, uint64_t aperture) {
        if (!gsm || window.gsm || !g.native() || g.live!=g.surface ||
            (g.surface&4095) || (g.ctl&((7u<<10)|(1u<<9))) ||
            g.stride<PanelMode::width/16 || g.stride>4095) return false;
        first=g.surface;
        end=(first+uint64_t(g.stride)*64*PanelMode::height+page-1)&~uint64_t(page-1);
        if (end>aperture || end>(1ull<<32)) return false;
        for (auto p=first/page;p<end/page;++p)
            if (!(gsm[p]&1) || gsm[p]==UINT64_MAX) return false;
        // Keep the GuC mappings below GUC_GGTT_TOP (0xfee00000).
        constexpr unsigned step=65536;
        for (uint64_t a=0x400000;a+offset[Count]<=0xfee00000ull;) {
            if (a<end && first<a+offset[Count]) { a=(end+step-1)&~uint64_t(step-1); continue; }
            unsigned i=0;
            while (i<offset[Count]/page && !gsm[a/page+i]) ++i;
            if (i==offset[Count]/page) {
                window={gsm+a/page,uint32_t(a),offset[Count]};
                return true;
            }
            a+=((i*page)/step+1)*step;
        }
        return false;
    }
};
}
