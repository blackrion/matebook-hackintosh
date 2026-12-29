// SPDX-License-Identifier: MIT
// Exercise the signed bundle's binding lifetime without opening an accelerator.
#import <Metal/Metal.h>
#import <objc/runtime.h>
#include <assert.h>
#include <dlfcn.h>
#include <string.h>
#include "../XeMTLDriver/LiveSurface.h"
#include "../XeMTLDriver/TextureTransfer.h"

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
    if (!retain) {
        BOOL rejected=NO;
        @try { (void)[pass valueForKey:@"currentWrites"]; }
        @catch (NSException *e) { rejected=[e.name isEqualToString:NSInvalidArgumentException]; }
        assert(rejected);
    }
    [compute setBuffer:nil offset:0 atIndex:30];
    assert(!observed && ![[pass valueForKey:@"currentWrites"] count]);
    @autoreleasepool {
        id first=[cb newBufferWithBytes:&value length:16 options:0];
        id second=[cb newBufferWithBytes:&value length:16 options:0];
        id<MTLBuffer> batch[2]={first,second};
        NSUInteger offs[2]={0,4};
        [compute setBuffers:batch offsets:offs withRange:NSMakeRange(2,2)];
        [compute setBufferOffset:8 atIndex:2];
        NSArray *ranged=[pass valueForKey:@"currentWrites"];
        assert(ranged.count==2 && ranged.firstObject==first && ranged.lastObject==second);
        [compute setBuffer:nil offset:0 atIndex:2];
        [compute setBuffer:nil offset:0 atIndex:3];
        [compute setBuffer:first offset:0 atIndex:30];
        NSArray *before=[pass valueForKey:@"currentWrites"];
        [compute setBuffer:second offset:0 atIndex:30];
        [compute setBuffer:first offset:0 atIndex:0];
        NSArray *after=[pass valueForKey:@"currentWrites"];
        assert(before.count==1 && before.firstObject==first);
        assert(after.count==2 && after.firstObject==first && after.lastObject==second);
        [[pass valueForKey:@"writes"] removeAllObjects];
        assert(![[pass valueForKey:@"currentWrites"] count]);
    }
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
        XeTextureRegion region={3*(bytes<<i),5,11*(bytes<<i),2,row,false};
        uint8_t input[2][48], output[2][48]={};
        memset(input,0x41+i,sizeof(input));
        assert(!IOSurfaceLock(s,0,NULL));
        uint8_t *base=IOSurfaceGetBaseAddressOfPlane(s,i);
        xeTransferRegion(base,region,input[0],sizeof(input[0]),true);
        assert(!IOSurfaceUnlock(s,0,NULL));
        assert(!IOSurfaceLock(s,kIOSurfaceLockReadOnly,NULL));
        xeTransferRegion(IOSurfaceGetBaseAddressOfPlane(s,i),region,output[0],sizeof(output[0]),false);
        assert(!IOSurfaceUnlock(s,kIOSurfaceLockReadOnly,NULL));
        for (unsigned line=0; line<2; ++line) {
            assert(!memcmp(input[line],output[line],region.widthBytes));
            assert(!output[line][region.widthBytes]);
        }
        assert(!xeVideoPlane(s,td,1-i,&p) && !xeVideoPlane(s,td,2,&p));
        td.pixelFormat=MTLPixelFormatBGRA8Unorm;
        assert(!xeVideoPlane(s,td,i,&p));
    }
    CFRelease(s);
}

// Exercise the system protocol itself, before any device can reach MTLAddDevice.
@protocol XeDeviceChecks <NSObject, MTLDevice>
- (instancetype)initWithAcceleratorPort:(mach_port_t)port;
- (BOOL)supportsSampleCount:(NSUInteger)count;
- (BOOL)metalAssertionsEnabled;
- (void)setMetalAssertionsEnabled:(BOOL)enabled;
@end

static BOOL checkRequiredWithReference(Class target, Class reference, Protocol *protocol) {
    unsigned count=0;
    BOOL valid=YES;
    for (int instance=0;instance<=1;++instance) {
        struct objc_method_description *methods=protocol_copyMethodDescriptionList(protocol,YES,instance,&count);
        for (unsigned i=0;i<count;++i) {
            SEL sel=methods[i].name;
            Method m=instance ? class_getInstanceMethod(target,sel):class_getClassMethod(target,sel);
            Method ref=reference ? (instance ? class_getInstanceMethod(reference,sel):class_getClassMethod(reference,sel)):NULL;
            if (m && (!strcmp(methods[i].types,method_getTypeEncoding(m)) ||
                      (ref && !strcmp(method_getTypeEncoding(ref),method_getTypeEncoding(m))))) continue;
            fprintf(stderr,"%s %s::%s expected %s, got %s\n",class_getName(target),protocol_getName(protocol),
                    sel_getName(sel),methods[i].types,m ? method_getTypeEncoding(m):"missing");
            valid=NO;
        }
        free(methods);
    }
    Protocol *__unsafe_unretained *parents=protocol_copyProtocolList(protocol,&count);
    for (unsigned i=0;i<count;++i) {
        if (!checkRequiredWithReference(target,reference,parents[i])) valid=NO;
    }
    free(parents);
    return valid;
}

static BOOL checkClassAgainstICL(const char *iclName, const char *xeName, unsigned *checkedProtocols) {
    Class icl=objc_getClass(iclName);
    Class xe=objc_getClass(xeName);
    if (!icl || !xe) {
        fprintf(stderr,"Missing DSC reference or Xe class: %s (%p) vs %s (%p)\n",
                iclName,(__bridge const void *)icl,xeName,(__bridge const void *)xe);
        return NO;
    }
    BOOL valid=YES;
    for (Class cursor=icl; cursor; cursor=class_getSuperclass(cursor)) {
        unsigned count=0;
        Protocol *__unsafe_unretained *protos=class_copyProtocolList(cursor,&count);
        for (unsigned i=0;i<count;++i) {
            Protocol *p=protos[i];
            (*checkedProtocols)++;
            if (![xe conformsToProtocol:p]) {
                fprintf(stderr,"%s missing ICL protocol %s (from %s)\n",xeName,protocol_getName(p),class_getName(cursor));
                valid=NO;
            }
            if (!checkRequiredWithReference(xe,icl,p)) valid=NO;
        }
        free(protos);
    }
    return valid;
}

static BOOL checkICLContractParity(void) {
    void *mps=dlopen("/System/Library/Frameworks/MetalPerformanceShaders.framework/MetalPerformanceShaders",RTLD_NOW|RTLD_LOCAL);
    void *icl=dlopen("/System/Library/Extensions/AppleIntelICLGraphicsMTLDriver.bundle/Contents/MacOS/AppleIntelICLGraphicsMTLDriver",RTLD_NOW|RTLD_LOCAL);
    if (!mps || !icl) {
        fprintf(stderr,"Failed to load 25G342 DSC reference images: mps=%p icl=%p\n",mps,icl);
        return NO;
    }
    static const struct { const char *icl, *xe; } pairs[]={
        {"MTLIGAccelDevice","XeMTLDevice"},
        {"MTLIGAccelCommandQueue","XeMTLNativeCommandQueue"},
        {"MTLIGAccelCommandBuffer","XeMTLNativeCommandBuffer"},
        {"MTLIGAccelBuffer","XeMTLNativeBuffer"},
        {"MTLIGAccelTexture","XeMTLNativeTexture"},
        {"MTLIGAccelBlitCommandEncoder","XeMTLNativeBlitEncoder"},
        {"MTLIGAccelComputeCommandEncoder","XeMTLNativeComputeEncoder"},
        {"MTLIGAccelRenderCommandEncoder","XeMTLNativeRenderEncoder"},
        {"MTLIGComputePipelineState","XeMTLComputePipelineState"},
        {"MTLIGRenderPipelineState","XeMTLRenderPipelineState"},
        {"MTLIGDepthStencilState","XeLiveDepth"},
        {"MTLIGSampler","XeMTLSamplerState"},
    };
    unsigned checked=0;
    for (unsigned i=0;i<sizeof(pairs)/sizeof(*pairs);++i) {
        if (!checkClassAgainstICL(pairs[i].icl,pairs[i].xe,&checked)) return NO;
    }
    printf("25G342 DSC AppleIntelICLGraphicsMTLDriver parity: %zu classes, %u protocol links and all @required selectors verified\n",
           sizeof(pairs)/sizeof(*pairs),checked);
    return YES;
}

static BOOL checkDevice(Class device) {
    Protocol *spi=objc_getProtocol("MTLDeviceSPI");
    if (!spi || !class_conformsToProtocol(device,spi) || ![device conformsToProtocol:spi]) {
        fputs("Metal registration: missing compile-time MTLDeviceSPI conformance\n",stderr);
        return NO;
    }
    if (!checkICLContractParity()) return NO;
    assert(![device alloc]);
    assert(setenv("XE_MTL_LIVE","1",1)==0);
    id<XeDeviceChecks> raw=[device alloc];
    assert(raw && [raw conformsToProtocol:spi]);
    assert([raw supportsSampleCount:1] && ![raw supportsSampleCount:0]);
    assert([raw supportsSampleCount:4]==[raw supportsTextureSampleCount:4]);
    assert(![raw isDepth24Stencil8PixelFormatSupported]);
    assert(![raw newHeapWithDescriptor:[MTLHeapDescriptor new]]);
    assert(![raw metalAssertionsEnabled]);
    [raw setMetalAssertionsEnabled:YES];
    assert([raw metalAssertionsEnabled]);
    // Follow the driver's invalid-port disposal path, never open an accelerator.
    assert(![raw initWithAcceleratorPort:MACH_PORT_NULL]);
    assert(unsetenv("XE_MTL_LIVE")==0 && ![device alloc]);
    puts("Metal registration: MTLDeviceSPI + MTLDevice ABI, instance and opt-in passed");
    return YES;
}

int main(int argc,char **argv) {
    @autoreleasepool {
        assert(argc==2);
        NSBundle *bundle=[NSBundle bundleWithPath:@(argv[1])];
        assert([bundle load] && bundle.principalClass);
        if (!checkDevice(bundle.principalClass)) return 1;
        checkBindings(YES);
        checkBindings(NO);
        checkPlanes(NO);
        checkPlanes(YES);
        puts("XeMTLNative resources: slot replacement, weak/inline lifetime and NV12/P010 plane transfers passed");
    }
    return 0;
}
