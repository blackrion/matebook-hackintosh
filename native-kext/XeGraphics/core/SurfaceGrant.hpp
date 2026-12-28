// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
namespace xe {
// KDK 25G342 IOSurfaceRoot::lookupSurface +0x58 calls tryRetain.
// A recycled numeric ID or a different surface sharing the descriptor is
// insufficient. The family cache already owns the expected object.
template<class Task,class Surface,class Lookup,class Drop>
bool authorizedSurface(Task owner,uint32_t id,Surface expected,Lookup lookup,Drop drop) {
    if (!owner || !id || !expected) return false;
    auto found=lookup(id,owner);
    if (!found) return false;
    bool same=found==expected;
    drop(found);
    return same;
}
}
