// SPDX-License-Identifier: MIT
#pragma once
#include "Family.hpp"

namespace xe {
// Family2 holds prepared resources through completion. The mailbox may
// only authorize a matching resource, never an unrelated display update.
template<class Pin,class Owner>
bool decodeDisplay(Owner &p,const DisplayArgs &args,Flip &f,Family::Transfer &transfer) {
    if (!args.valid || !__atomic_load_n(&p.enabled,__ATOMIC_ACQUIRE)) return false;
    if (!args.resource) {
        f.display=true;
        return true;
    }
    f.fence=__atomic_load_n(&p.staged,__ATOMIC_ACQUIRE);
    auto i=__atomic_load_n(&p.target,__ATOMIC_ACQUIRE);
    if (!f.fence) {
        // Only our prepared index-zero allocation has a linear alias.
        // No VA, IOSurface ID or client resource can stand in for it.
        if (args.surface || p.displayResource[0]!=args.resource || p.pool) return false;
        f.display=true;
        f.ggtt=p.owner.boot.linearScanout();
        return f.ggtt && !__atomic_load_n(&p.staged,__ATOMIC_ACQUIRE);
    }
    if (f.fence<=__atomic_load_n(&p.retired,__ATOMIC_ACQUIRE)) return false;
    f.dpt=true;
    if (i==3) {
        if (!args.surface) return false;
        for (auto item:p.displayResource) if (item) return false;
        auto scan=__atomic_exchange_n(&p.pending,nullptr,__ATOMIC_ACQ_REL);
        if (!scan) return false;
        transfer.pages={scan,Pin::pin,Pin::page,Pin::drop};
        if (scan->offer.owner!=args.surface || scan->fence!=f.fence ||
            f.fence!=__atomic_load_n(&p.staged,__ATOMIC_ACQUIRE)) return false;
        transfer.offer=scan->offer;
        transfer.provider=&p;
        transfer.acquire=Owner::acquire;
        return true;
    }
    if (i>=3 || args.surface || p.displayResource[i]!=args.resource) return false;
    f.ggtt=p.owner.boot.scanout(i);
    return f.ggtt && f.fence==__atomic_load_n(&p.staged,__ATOMIC_ACQUIRE);
}
}
