// SPDX-License-Identifier: MIT
#pragma once
#include "../../XeMTLDriver/Segment.h"
namespace xe {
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
