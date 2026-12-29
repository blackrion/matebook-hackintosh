// SPDX-License-Identifier: MIT
#pragma once
#include "../../XeMTLDriver/Segment.h"
namespace xe {
static_assert(sizeof(XeBatchExec)==24 && offsetof(XeBatchExec,batchBytes)==20);
// Snapshot each header before advancing. Never trust a second length read.
template<class Dispatch> bool walkCommands(const uint8_t *p,uintptr_t left,Dispatch dispatch) {
    if (!p || !left || (left&3) || left>UINTPTR_MAX-uintptr_t(p)) return false;
    while (left) {
        XeCommandHeader h;
        if (left<sizeof(h)) return false;
        __builtin_memcpy(&h,p,sizeof(h));
        if (h.bytes>left || (h.bytes&3)) return false;
        switch (h.opcode) {
        case 2: if (h.bytes!=sizeof(XeKernelCommand)) return false; break;
        case XeBatchExecOpcode: if (h.bytes!=sizeof(XeBatchExec)) return false; break;
        case XeInlineMI: if (h.bytes<20 || h.bytes>sizeof(XeInlineBatch)) return false; break;
        default: return false;
        }
        if (!dispatch(p,h.bytes,h.opcode)) return false;
        p+=h.bytes;
        left-=h.bytes;
    }
    return true;
}
// Walk the kernel-owned padded list in place. Only the inline M1 fixture
// needs a compact array of at most XeMaxResources pointers.
template<class T> unsigned firstPrepared(T *const *items,unsigned capacity) {
    if (!items || !capacity || capacity%8 || capacity>8*((4096+5)/6)) return capacity;
    unsigned first=capacity;
    for (unsigned i=0;i<capacity;++i) if (items[i]) {
        if (i%8>=6) return capacity;
        if (first==capacity) first=i;
    }
    return first;
}
// Match the shared namespace lookup by identity, never by list index or VA.
template<class T,class Lookup> unsigned preparedBatch(uint32_t id,T *const *items,unsigned count,Lookup lookup) {
    if (!id || !items || !count) return count;
    void *object=nullptr;
    if (!lookup(id,&object) || !object) return count;
    for (unsigned i=0;i<count;++i) if (items[i]==object) return i;
    return count;
}
// Match ICL 0x65aaa. The queue releases a successful list at 0x461a0.
// Family2 owns namespace lookup, group validation and prepare/complete.
template<class List,class Shared,class Header,class Shmem>
List *parseFamilyList(Shared *shared,const Header *header,Shmem *shmem) {
    if (!shared || !header || !shmem) return nullptr;
    auto list=new List;
    if (list && !list->initWithSharedResourceList(shared,header,shmem)) {
        list->release();
        return nullptr;
    }
    return list;
}

// 25G342 33acc/33b5d/33bc2: capacity is eight pointers per group,
// not the submitted resource count. Never dereference padding.
template<class T>
unsigned unpackFamilyList(T *const *items,unsigned capacity,T *(&out)[XeMaxResources]) {
    if (!items || !capacity || capacity%8 || capacity>8*XeMaxGroups) return 0;
    unsigned count=0;
    for (unsigned i=0;i<capacity;++i) {
        if (!items[i]) continue;
        if (i%8>=6 || count==XeMaxResources) return 0;
        for (unsigned j=0;j<count;++j) if (items[i]==out[j]) return 0;
        out[count++]=items[i];
    }
    return count;
}
}
