// SPDX-License-Identifier: MIT
#pragma once
#include "Lifecycle.hpp"

namespace xe {
// One internal resource (Family2 0x4a599, index 0). Its DMA command lives
// for the entire platform lease. Only the bootstrap root may map it.
// Serialized by device.gate. No client Session handles or user addresses.
class KernelScanout {
    AddressSpace *owner=nullptr;
    void *mapping=nullptr;
    uint64_t base=0;
    unsigned bytes=0;
    bool prepared=false;
    static bool erase(PPGTT &pt,uint64_t va,unsigned size) {
        while (size) {
            size-=PPGTT::page;
            if (!pt.unmap(va+size,PPGTT::page)) return false;
        }
        return true;
    }
public:
    bool active() const { return mapping!=nullptr; }
    bool owns(void *map) const { return map && map==mapping; }
    // Family2 can cache a PTE after complete. Do not admit a new display
    // client solely because the old VA is still resident.
    void setPrepared(void *map,bool value) { if (owns(map)) prepared=value; }
    bool ready() const { return active() && prepared; }
    template<class Page>
    bool commit(AddressSpace &space,void *map,uint64_t va,unsigned size,Page page) {
        if (!map || space.dedicated || space.pending || !va || !size ||
            (va|size)%PPGTT::page || size>32*1024*1024 || va>PPGTT::limit-size) return false;
        auto &pt=space.pt;
        if (mapping) {
            if (&space!=owner || !owns(map) || va!=base || bytes!=size) return false;
            for (unsigned i=0;i<size;i+=PPGTT::page) {
                auto pa=page(i/PPGTT::page);
                if (!pa || (pt.entry(va+i)&~4095ull)!=pa) return false;
            }
            return true;
        }
        if (pt.tables()!=1) return false;
        for (unsigned i=0;i<size;i+=PPGTT::page) {
            auto pa=page(i/PPGTT::page);
            if (!pa || pa>=(1ull<<46) || !pt.map(va+i,pa,PPGTT::page)) {
                erase(pt,va,i);
                return false;
            }
        }
        __atomic_thread_fence(__ATOMIC_RELEASE);
        owner=&space;
        mapping=map;
        base=va;
        bytes=size;
        return true;
    }
    bool release(AddressSpace &space,void *map) {
        if (&space!=owner || !owns(map) || space.dedicated || space.pending || !erase(space.pt,base,bytes)) return false;
        __atomic_thread_fence(__ATOMIC_RELEASE);
        owner=nullptr;
        mapping=nullptr;
        prepared=false;
        return true;
    }
    bool resume(AddressSpace &space) const {
        // D3 does not revoke Family2's prepared resource. The pinned table
        // pool survives reset and Boot::prepare reinstalls this same root.
        return mapping ? &space==owner && !space.dedicated && !space.pending && space.pt.tables()>1 : space.renew();
    }
};
}
