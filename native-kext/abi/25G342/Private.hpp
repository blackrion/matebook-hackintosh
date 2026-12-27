// SPDX-License-Identifier: MIT
#pragma once
#include <IOKit/graphics/IOAccelerator.h>

// x86_64 MetaClass C1: movl $classSize,%ecx immediately before
// OSMetaClass C2. Opaque storage only. No private calls or extra virtuals.
// The offline build completes inherited slots from KDK relocations.
static_assert(sizeof(IOAccelerator) == 0x88); // IOGraphicsFamily C2 0x24c3f
class IOGraphicsAccelerator2 : public IOAccelerator {
    OSDeclareAbstractStructors(IOGraphicsAccelerator2)
    unsigned char opaque[0xdd8 - sizeof(IOAccelerator)];
};
static_assert(sizeof(IOGraphicsAccelerator2) == 0xdd8); // Family2 0x3a283

class AppleGraphicsDeviceControl : public IOService {
    OSDeclareAbstractStructors(AppleGraphicsDeviceControl)
    unsigned char opaque[0x110 - sizeof(IOService)];
};
static_assert(sizeof(AppleGraphicsDeviceControl) == 0x110); // AGDC 0xe0f
