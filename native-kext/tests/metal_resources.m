// SPDX-License-Identifier: MIT
// Exercise the signed bundle's binding lifetime without opening an accelerator.
#import <Metal/Metal.h>
#include <assert.h>
#include "../XeMTLDriver/LiveSurface.h"

@interface TestBuffer : NSObject
@property(nonatomic,weak) id device;
@property(nonatomic) NSUInteger length;
@property(nonatomic) uint64_t gpuAddress;
@end
@implementation TestBuffer
@end

@interface TestCommandBuffer : NSObject
@property(nonatomic) BOOL retainedReferences;
@property(nonatomic,strong) id inlineStorage;
@end
@implementation TestCommandBuffer
- (id)device { return self; }
- (id)newBufferWithBytes:(const void *)bytes length:(NSUInteger)n options:(MTLResourceOptions)o {
    assert(bytes && n && !o);
    TestBuffer *b=[TestBuffer new];
    b.device=self;
    b.length=n;
    b.gpuAddress=0x100000;
    return b;
}
- (void)keepDriverBuffer:(id)b { self.inlineStorage=b; }
@end

static void checkBindings(BOOL retain) {
    TestCommandBuffer *cb=[TestCommandBuffer new];
    cb.retainedReferences=retain;
    id pass=[NSClassFromString(@"XeLivePass") new];
    id encoder=[NSClassFromString(@"XeMTLNativeComputeEncoder") new];
    assert(pass && encoder);
    [pass setValue:cb forKey:@"cb"];
    [encoder setValue:pass forKey:@"pass"];
    id<MTLComputeCommandEncoder> compute=encoder;
    __weak id observed;
    unsigned value=1;
    @autoreleasepool {
        id<MTLBuffer> b=[cb newBufferWithBytes:&value length:sizeof(value) options:0];
        observed=b;
        for (unsigned i=0;i<1000;i++) [compute setBuffer:b offset:0 atIndex:30];
        NSArray *bound=[pass valueForKey:@"currentWrites"];
        assert(bound.count==1 && bound.firstObject==b);
    }
    assert((observed!=nil)==retain);
    [compute setBuffer:nil offset:0 atIndex:30];
    assert(!observed && ![[pass valueForKey:@"currentWrites"] count]);
    @autoreleasepool {
        [compute setBytes:&value length:sizeof(value) atIndex:30];
        observed=[[pass valueForKey:@"currentWrites"] firstObject];
    }
    // Inline bytes are driver-owned, even for an unretained command buffer.
    @autoreleasepool {
        assert(observed && (retain || cb.inlineStorage==observed));
        [compute setBuffer:nil offset:0 atIndex:30];
        cb.inlineStorage=nil;
    }
    assert(!observed);
}

static void checkPlanes(BOOL ten) {
    unsigned bytes=ten ? 2:1;
    unsigned row=320*bytes, offset=row*128+4096; // padded rows and a gap between planes
    NSArray *planes=@[
        @{(id)kIOSurfacePlaneWidth:@256,(id)kIOSurfacePlaneHeight:@128,
          (id)kIOSurfacePlaneBytesPerElement:@(bytes),(id)kIOSurfacePlaneBytesPerRow:@(row),
          (id)kIOSurfacePlaneOffset:@0,(id)kIOSurfacePlaneSize:@(row*128)},
        @{(id)kIOSurfacePlaneWidth:@128,(id)kIOSurfacePlaneHeight:@64,
          (id)kIOSurfacePlaneBytesPerElement:@(2*bytes),(id)kIOSurfacePlaneBytesPerRow:@(row),
          (id)kIOSurfacePlaneOffset:@(offset),(id)kIOSurfacePlaneSize:@(row*64)}];
    IOSurfaceRef s=IOSurfaceCreate((__bridge CFDictionaryRef)@{
        (id)kIOSurfaceWidth:@256,(id)kIOSurfaceHeight:@128,(id)kIOSurfacePlaneInfo:planes,
        (id)kIOSurfacePixelFormat:@(ten ? 0x78343230:0x34323076),(id)kIOSurfaceAllocSize:@(offset+row*64)});
    assert(s);
    for (unsigned i=0;i<2;i++) {
        MTLPixelFormat fmt=ten ? (i ? MTLPixelFormatRG16Unorm:MTLPixelFormatR16Unorm)
                               : (i ? MTLPixelFormatRG8Unorm:MTLPixelFormatR8Unorm);
        MTLTextureDescriptor *td=[MTLTextureDescriptor texture2DDescriptorWithPixelFormat:fmt
            width:256u>>i height:128u>>i mipmapped:NO];
        td.storageMode=MTLStorageModeShared;
        XePlaneLayout p;
        assert(xeVideoPlane(s,td,i,&p));
        assert(p.offset==(i ? offset:0) && p.pitch==row && p.element==(bytes<<i));
        assert(!xeVideoPlane(s,td,1-i,&p) && !xeVideoPlane(s,td,2,&p));
        td.pixelFormat=MTLPixelFormatBGRA8Unorm;
        assert(!xeVideoPlane(s,td,i,&p));
    }
    CFRelease(s);
}

int main(int argc,char **argv) {
    @autoreleasepool {
        assert(argc==2);
        NSBundle *bundle=[NSBundle bundleWithPath:@(argv[1])];
        assert([bundle load] && bundle.principalClass);
        checkBindings(YES);
        checkBindings(NO);
        checkPlanes(NO);
        checkPlanes(YES);
        puts("XeMTLNative resources: slot replacement, weak/inline lifetime and NV12/P010 plane layout passed");
    }
    return 0;
}
