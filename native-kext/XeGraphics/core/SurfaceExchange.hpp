// SPDX-License-Identifier: MIT
#pragma once
#include "Resource.hpp"
#include "../../XeFramebuffer/core/Transaction.hpp"

namespace xe {
// Called under the same device gate as dispatchBatch. IOSurfaceID names a
// publication, never grants access. The adapter supplies the descriptor
// resolved in the importing task and the producer's actual completion stamp.
class SurfaceExchange {
    DptPool &pool;
    Graphics &gpu;
    bool writing(DptPool::Key k,void *descriptor) const {
        if (!gpu.clients || !k.fence) return false;
        for (auto &s:gpu.clients->slots)
            if (s.state==Contexts::Running && s.kind!=Contexts::Display && s.primaryWrite &&
                s.last==k.fence && s.access[0]==descriptor) return true;
        return false;
    }
public:
    SurfaceExchange(DptPool &p,Graphics &g):pool(p),gpu(g) {}
    uint32_t publish(AddressSpace &producer,DptPool::Key k,const XeSurfaceLayout &layout,Pages p) {
        if (producer.display || producer.inFlight()!=k.fence || !writing(k,p.descriptor)) return 0;
        return pool.insert(k,layout,{p.descriptor,p.pin,p.page,p.drop});
    }
    bool flip(AddressSpace &consumer,DptPool::Key k,Transaction &pipe,uint64_t guard) {
        if (!gpu.clients || !consumer.display || !consumer.inFlight() ||
            unsigned(consumer.lane)>=Contexts::capacity) return false;
        auto &s=gpu.clients->slots[consumer.lane];
        if (s.kind!=Contexts::Display || s.state!=Contexts::Running || s.owner!=consumer.root() ||
            s.last!=consumer.inFlight() || s.waitingOn>=Contexts::capacity ||
            gpu.clients->slots[s.waitingOn].last!=k.fence || !pool.owns(k,s.access[0])) return false;
        return pipe.submitSurface(pool,k,s.last,guard);
    }
    bool import(AddressSpace &consumer,DptPool::Key k,void *authorized,uint64_t va,Resource &view) {
        DptPool::Pages p{};
        unsigned n=0;
        if (!consumer.display || !writing(k,authorized) || !pool.retain(k,authorized,p,n)) return false;
        if (view.prepare(consumer,authorized,va,n,{p.descriptor,p.pin,p.page,p.drop})) return true;
        pool.release(k);
        return false;
    }
};
}
