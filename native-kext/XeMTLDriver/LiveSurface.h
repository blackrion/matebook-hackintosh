// SPDX-License-Identifier: MIT
#pragma once
#import <IOSurface/IOSurface.h>
#import <Metal/Metal.h>
#include "Surface.h"

// 25G342 ICL computes the plane displacement from plane zero. XeGraphics
// maps the entire authorized backing and validates this same layout.
static inline bool xeVideoPlane(IOSurfaceRef s,MTLTextureDescriptor *d,NSUInteger plane,XePlaneLayout *out) {
    if (!s || plane>1 || IOSurfaceGetPlaneCount(s)!=2 || d.storageMode!=MTLStorageModeShared) return false;
    uint32_t format=IOSurfaceGetPixelFormat(s);
    bool ten=format==0x78343230; // x420
    if (!ten && format!=0x34323076) return false; // 420v
    MTLPixelFormat expected=ten ? (plane ? MTLPixelFormatRG16Unorm:MTLPixelFormatR16Unorm)
                                : (plane ? MTLPixelFormatRG8Unorm:MTLPixelFormatR8Unorm);
    if (d.pixelFormat!=expected) return false;
    uintptr_t base=(uintptr_t)IOSurfaceGetBaseAddressOfPlane(s,0);
    if (!base || base!=(uintptr_t)IOSurfaceGetBaseAddress(s)) return false;
    XeSurfaceLayout layout={ten ? XeP010:XeNV12,2,0,IOSurfaceGetWidth(s),IOSurfaceGetHeight(s),IOSurfaceGetAllocSize(s),{}};
    for (unsigned i=0;i<2;i++) {
        uintptr_t addr=(uintptr_t)IOSurfaceGetBaseAddressOfPlane(s,i);
        if (addr<base) return false;
        layout.plane[i]=(XePlaneLayout){IOSurfaceGetWidthOfPlane(s,i),IOSurfaceGetHeightOfPlane(s,i),
            IOSurfaceGetBytesPerElementOfPlane(s,i),IOSurfaceGetBytesPerRowOfPlane(s,i),addr-base};
    }
    if (!xeValidSurface(&layout)) return false;
    XePlaneLayout selected=layout.plane[plane];
    if (selected.width!=d.width || selected.height!=d.height || selected.pitch>131072) return false;
    *out=selected;
    return true;
}
