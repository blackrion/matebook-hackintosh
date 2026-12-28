// SPDX-License-Identifier: MIT
#include "Contexts.hpp"
#include "Counters.hpp"
#include "Stamp.hpp"
#ifdef KERNEL
#include <IOKit/IOLib.h>
#include "Breadcrumb.hpp"
#endif
#include "../hw/MTL.hpp"
namespace xe {
static_assert(Contexts::stride==mtl::ringBytes+mtl::contextBytes);
static_assert(Contexts::stamp(Contexts::capacity)<=mtl::page);
void Contexts::bind(XeMMIO m,void *a,uint32_t va,void *p,uint32_t stamps) {
    io=m;
    arena=static_cast<uint8_t *>(a);
    base=va;
    tokens=static_cast<uint8_t *>(p);
    pageVA=stamps;
}
bool Contexts::send(unsigned i,const uint32_t *msg,unsigned n) {
    if (!ct || ct->put(msg,n,++sequence)!=CTB::ok) return false;
    ++slots[i].bells;
    return true;
}
bool Contexts::fault(const uint32_t *msg,unsigned n) {
    if (!((n==2 && msg[0]==0x90001008) || ((n==2 || n==3) && msg[0]==0x90006000)) ||
        msg[1]<first || msg[1]>=first+capacity) return false;
    auto &s=slots[msg[1]-first];
    if (s.state!=Free && !s.faulted) {
        s.faulted=true;
        graphicsCounters.add(Counters::dispatch_faults);
    }
    return true;
}
bool Contexts::late(const uint32_t *msg,unsigned n) const {
    return ((n==2 && msg[0]==0x90004600) || (n==3 && msg[0]==0x90001002)) &&
        msg[1]>=first && msg[1]<first+capacity && slots[msg[1]-first].state==Quarantined;
}
bool Contexts::ack(unsigned i,unsigned mode) {
    // Only one administrative command outstanding on GT0. Never invalidate
    // the shared CT on a missing or stale context acknowledgement.
    for (unsigned retry=0;retry<2000;++retry) {
        uint32_t msg[3]{};
        unsigned n=0;
        uint16_t fence=0;
        auto r=ct->get(msg,3,n,fence);
        if (r==CTB::empty) { io.delayUS(1); continue; }
        if (r!=CTB::ok) return false;
        if (fault(msg,n)) continue;
        if (msg[1]!=first+i) {
            // A late DONE cannot unquarantine or poison another slot.
            if (late(msg,n)) continue;
            return false;
        }
        return mode==2 ? n==2 && msg[0]==0x90004600 :
            n==3 && msg[0]==0x90001002 && msg[2]==mode;
    }
    return false;
}
bool Contexts::start(unsigned i) {
    auto &s=slots[i];
    s.state=Quarantined;
    uint32_t desc=0, engine=s.kind==Compute ? 4:s.kind==Copy ? 3:0, id=first+i;
    if (!mtl::lrc({nullptr,arena+i*stride,0,stride},base+i*stride,s.root,engine,0,0,desc)) return false;
    s.tail=0;
    __atomic_store_n(word(i),0,__ATOMIC_RELEASE);
    uint32_t reg[]={0x20004502,1,id,engine,1,0,0,0,0,0,desc,0};
    uint32_t policy[]={0x2000100b,id,0x20030001,s.kind==Display?1u:2u,
                       0x20010001,1000,0x20020001,640000};
    uint32_t enable[]={0x20001001,id,1};
    if (!send(i,reg,12) || !send(i,policy,8) || !send(i,enable,3) || !ack(i,1)) return false;
    if (s.faulted) return false;
    s.state=Ready;
#ifdef KERNEL
    XE_FIRST("XeGFX: GuC registered id=%u class=%u desc=0x%x\n",id,engine,desc);
#endif
    return true;
}
int Contexts::open(uint64_t owner,Kind kind,uint64_t root) {
    if (!ct || !owner || kind>Copy || !mtl::pte(root,0)) return -1;
    for (auto &s:slots) if (s.owner==owner && s.kind==kind) return -1;
    for (unsigned i=0;i<capacity;++i) {
        auto &s=slots[i];
        if ((i==0)!=(kind==Display) || s.state!=Free || !available(i)) continue;
        s.owner=owner;
        s.root=root;
        s.kind=kind;
        return start(i) ? int(i):-1;
    }
    ++refused;
    return -1;
}
bool Contexts::submit(unsigned i,uint64_t owner,uint64_t token,const Batch *batch,uint32_t event) {
    if (!ct || i>=capacity || !available(i) || token>UINT32_MAX) return false;
    auto &s=slots[i];
    if (s.owner!=owner || s.state!=Ready || s.faulted || token<=s.last) return false;
    // One Family2 timeline in M1. Unrelated engines cannot overtake a fence.
    if (event) for (auto &other:slots) if (other.family) return false;
    auto ring=reinterpret_cast<uint32_t *>(arena+i*stride);
    auto append=[&](const uint32_t (&commands)[8]) {
        __builtin_memcpy(ring+s.tail/4,commands,sizeof(commands));
        s.tail=(s.tail+sizeof(commands))%mtl::ringBytes;
    };
    auto invalidate=[&] {
        // MTL jobPre. No ASID: invalidate before any client VA is fetched.
        if (s.kind==Copy) {
            append({0x02800101,0x13044002,(pageVA+stamp(i)+8)|4u,0,uint32_t(token),0x02800100,0,0});
        } else {
            bool compute=s.kind==Compute;
            append({0x02800101,compute ? 0x7a000004u:0x7a000404u,
                compute ? 0x20344c0cu:0x20344c1cu,0xd0,0,0,0,0x02800100});
        }
    };
    if (batch) {
        unsigned wait=capacity;
        for (unsigned j=0;j<capacity;++j) {
            auto &other=slots[j];
            if (!other.access[0]) continue;
            for (auto ptr:batch->access) if (ptr)
                for (auto prev:other.access) if (ptr==prev && ptr!=batch->primary) return false;
            for (unsigned k=1;k<XeMaxResources;++k)
                if (other.access[k]==batch->primary) return false;
            if (other.access[0]!=batch->primary) continue;
            if (other.state!=Running || s.kind!=Display || batch->writes ||
                other.kind==Display || wait!=capacity) return false;
            wait=j;
        }
        if (event) invalidate();
        // Pad before wrapping so a command never straddles the ring end.
        unsigned bytes=((batch->length+(wait<capacity ? 5:0)+7)&~7u)*4;
        if (s.tail+bytes>mtl::ringBytes) {
            __builtin_memset(ring+s.tail/4,0,mtl::ringBytes-s.tail);
            s.tail=0;
        }
        auto dst=ring+s.tail/4;
        __builtin_memset(dst,0,bytes);
        if (wait<capacity) {
            // Gen12.5 MI_SEMAPHORE_WAIT, GGTT, equal, GPU polling.
            dst[0]=0x0e40c003; dst[1]=slots[wait].last;
            dst[2]=pageVA+stamp(wait); dst+=5;
            s.waitingOn=wait;
        }
        __builtin_memcpy(dst,batch->packet.words,batch->length*4);
        s.tail=(s.tail+bytes)%mtl::ringBytes;
        s.primaryWrite=batch->writes;
        __builtin_memcpy(s.access,batch->access,sizeof(s.access));
    }
    s.family=event;
    if (event) {
        s.timestamp=!batch;
        if (s.timestamp) {
            invalidate();
            // RING_CTX_TIMESTAMP relative to the current engine. Never
            // accept a destination from the untrusted timestamp packet.
            __atomic_store_n(word(i)+4,UINT32_MAX,__ATOMIC_RELEASE);
            append({0x12480002,0x3a8,pageVA+stamp(i)+16,0,0,0,0,0});
        }
        // MTL jobPost. Complete cache writes before publishing either
        // timeline. The lane token precedes the Family2 event and IRQ.
        if (s.kind==Copy) {
            append({0x04000000,0x13004002,(pageVA+stamp(i))|4u,0,uint32_t(token),0,0,0});
        } else {
            append({0x04000000,0x7a000204,s.kind==Compute ? 0x1000a0u:0x101010a1u,0,0,0,0,0});
            append({0x10400002,pageVA+stamp(i),0,uint32_t(token),0,0,0,0});
        }
        append({0x10400002,pageVA+StampBank::offset(0),0,event,0x01000000,0x04000001,0x02800000,0});
    } else {
        append({0x04000001,0x10400002,pageVA+stamp(i),0,uint32_t(token),0x01000000,0x02800000,0});
    }
    __atomic_store_n(ring+(mtl::ringBytes+mtl::page)/4+7,s.tail,__ATOMIC_RELEASE);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    uint32_t schedule[]={0x20001000,first+i};
    s.state=Quarantined;
    if (!send(i,schedule,2)) return false;
#ifdef KERNEL
    XE_FIRST("XeGFX: GuC doorbell id=%u token=%u event=%u\n",first+i,uint32_t(token),event);
#endif
    s.last=uint32_t(token);
    ++s.submissions;
    s.state=Running;
    return true;
}
bool Contexts::retire(unsigned i,uint64_t owner,uint64_t token) {
    if (!ct || i>=capacity) return false;
    auto &s=slots[i];
    if (s.owner!=owner || s.state!=Running || s.faulted || token!=s.last ||
        __atomic_load_n(word(i),__ATOMIC_ACQUIRE)!=token) return false;
    if (s.family && s.timestamp && __atomic_load_n(word(i)+4,__ATOMIC_ACQUIRE)==UINT32_MAX)
        return false;
    if (s.family && __atomic_load_n(reinterpret_cast<uint32_t *>(tokens+StampBank::offset(0)),
                                    __ATOMIC_ACQUIRE)!=s.family) return false;
    s.state=Ready;
    s.family=0;
    s.primaryWrite=false;
    s.surface=nullptr;
    __builtin_memset(s.access,0,sizeof(s.access));
    s.waitingOn=capacity;
    return true;
}
bool Contexts::revoke(unsigned i,uint64_t owner,bool fault) {
    if (i>=capacity || !owner || slots[i].owner!=owner) return false;
    auto &s=slots[i];
    if (s.state==Quarantined || (fault && s.state!=Running)) return false;
    if (fault) graphicsCounters.add(Counters::hang);
    if (s.state!=Banned && s.state!=Parked) {
        s.state=Quarantined;
        // GuC 70 immediate preemption on the guilty context only.
        uint32_t immediate[]={0x2000100b,first+i,0x20020001,1};
        if (fault && !send(i,immediate,4)) return false;
        uint32_t disable[]={0x20001001,first+i,0}, drop[]={0x20004503,first+i};
        if (!send(i,disable,3) || !ack(i,0) || !send(i,drop,2) || !ack(i,2)) return false;
    }
    if (!fault) { s={}; return true; }
    graphicsCounters.add(Counters::reset);
    if (s.kind!=Display) graphicsCounters.add(Counters::banned_clients);
    s.family=0;
    s.primaryWrite=false;
    s.surface=nullptr;
    __builtin_memset(s.access,0,sizeof(s.access));
    s.waitingOn=capacity;
    ++s.resets;
    s.state=Banned;
    return s.kind!=Display || start(i);
}
bool Contexts::busy() const {
    for (auto &s:slots) if (s.state==Running || s.state==Quarantined) return true;
    return false;
}
void Contexts::park() {
    ct=nullptr; // only after verified GT reset
    for (auto &s:slots) {
        if (s.state==Ready) s.state=Parked;
        else if (s.state==Running || s.state==Quarantined) s.state=Banned;
    }
}
bool Contexts::resume(GuCPhysCT &bus) {
    if (ct || !arena || !tokens) return false;
    ct=&bus;
    ct->clients=this;
    for (unsigned i=0;i<capacity;++i) if (slots[i].state==Parked) {
        if (!start(i)) return false;
        ++restored;
    }
    return true;
}
}
