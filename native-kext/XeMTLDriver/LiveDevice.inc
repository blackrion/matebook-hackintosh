// SPDX-License-Identifier: MIT
// Compile-time Mach-O protocol conformance is declared in MetalSPI.h and
// uniquified by libobjc against Metal.framework without runtime patching.
+ (instancetype)allocWithZone:(NSZone *)zone {
    if (!xeLiveEnabled()) return nil;
    Protocol *spi=objc_getProtocol("MTLDeviceSPI");
    return spi && class_conformsToProtocol(self,spi) ? [super allocWithZone:zone]:nil;
}
+ (instancetype)deviceWithAcceleratorPort:(io_service_t)port {
    if (!MACH_PORT_VALID(port)) return nil;
    return [[self alloc] initWithAcceleratorPort:port];
}
- (instancetype)initWithAcceleratorPort:(io_service_t)port {
    if (!xeLiveEnabled() || !MACH_PORT_VALID(port) || !IOObjectConformsTo(port,"XeGraphics") || !xeResolveABI()) {
        // ARC consumes the zero-filled allocation. _MTLDevice's destructor
        // requires dispatch objects which only exist after super initialization.
        object_setClass(self,NSObject.class);
        return nil;
    }
    self=[super initWithAcceleratorPort:port];
    return self;
}
- (NSString *)name { return @"Intel Xe-LPG (8086:7D55)"; }
- (uint64_t)registryID { return [super registryID]; }
- (BOOL)hasUnifiedMemory { return YES; }
- (BOOL)isLowPower { return YES; }
- (BOOL)isHeadless { return NO; }
- (BOOL)isRemovable { return NO; }
- (uint64_t)recommendedMaxWorkingSetSize { return NSProcessInfo.processInfo.physicalMemory/2; }
- (NSUInteger)maxBufferLength { return 512ul*1024*1024; }
- (MTLSize)maxThreadsPerThreadgroup { return MTLSizeMake(XeMaxThreadsPerGroup,XeMaxThreadsPerGroup,XeMaxThreadsPerGroup); }
- (NSUInteger)maxThreadgroupMemoryLength { return XeMaxThreadgroupMemory; }
// No complete Metal family yet. Partial dispatch, MRT and MSAA support must
// not opt applications into a family contract they cannot use.
- (BOOL)supportsFamily:(MTLGPUFamily)family { (void)family; return NO; }
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
- (BOOL)supportsFeatureSet:(MTLFeatureSet)set { (void)set; return NO; }
#pragma clang diagnostic pop
- (BOOL)supportsTextureSampleCount:(NSUInteger)n { return n==XeSampleCount; }
- (BOOL)supportsSampleCount:(NSUInteger)n { return [self supportsTextureSampleCount:n]; }
- (BOOL)isDepth24Stencil8PixelFormatSupported { return NO; }
// No private feature profile or optional arithmetic modes have passed validation.
- (NSUInteger)featureProfile { return 0; }
- (NSUInteger)halfFPConfig { return 0; }
- (NSUInteger)singleFPConfig { return 0; }
- (NSUInteger)doubleFPConfig { return 0; }
- (BOOL)metalAssertionsEnabled {
    return [objc_getAssociatedObject(self,@selector(metalAssertionsEnabled)) boolValue];
}
- (void)setMetalAssertionsEnabled:(BOOL)enabled {
    objc_setAssociatedObject(self,@selector(metalAssertionsEnabled),@(enabled),OBJC_ASSOCIATION_RETAIN);
}

// The current resource path uses direct allocations. Do not manufacture heap,
// sparse, indirect or function-table objects for unsupported requests.
- (MTLSizeAndAlign)heapBufferSizeAndAlignWithLength:(NSUInteger)n options:(MTLResourceOptions)options {
    (void)n; (void)options; return (MTLSizeAndAlign){0,1};
}
- (MTLSizeAndAlign)heapTextureSizeAndAlignWithDescriptor:(MTLTextureDescriptor *)descriptor {
    (void)descriptor; return (MTLSizeAndAlign){0,1};
}
- (id<MTLHeap>)newHeapWithDescriptor:(MTLHeapDescriptor *)descriptor { (void)descriptor; return nil; }
- (NSUInteger)minimumTextureBufferAlignmentForPixelFormat:(MTLPixelFormat)format {
    (void)format; return 0;
}
- (MTLSize)sparseTileSizeWithTextureType:(MTLTextureType)type pixelFormat:(MTLPixelFormat)format sampleCount:(NSUInteger)n {
    (void)type; (void)format; (void)n; return MTLSizeMake(0,0,0);
}
- (MTLSize)sparseTileSizeWithTextureType:(MTLTextureType)type pixelFormat:(MTLPixelFormat)format sampleCount:(NSUInteger)n sparsePageSize:(MTLSparsePageSize)size {
    (void)size; return [self sparseTileSizeWithTextureType:type pixelFormat:format sampleCount:n];
}
- (id<MTLIndirectCommandBuffer>)newIndirectCommandBufferWithDescriptor:(MTLIndirectCommandBufferDescriptor *)d maxCount:(NSUInteger)n options:(MTLResourceOptions)o {
    (void)d; (void)n; (void)o; return nil;
}
- (id)newIndirectComputeCommandEncoderWithBuffer:(id)buffer { (void)buffer; return nil; }
- (id)newIndirectRenderCommandEncoderWithBuffer:(id)buffer { (void)buffer; return nil; }
- (id<MTLVisibleFunctionTable>)newVisibleFunctionTableWithDescriptor:(MTLVisibleFunctionTableDescriptor *)d {
    (void)d; return nil;
}
- (uint32_t)initialKernelCommandShmemSize { return 0x20000; }
- (uint32_t)initialSegmentListShmemSize { return 0x20000; }
- (Class)bufferClass { return XeMTLNativeBuffer.class; }
- (id<MTLCommandQueue>)newCommandQueueWithDescriptor:(MTLCommandQueueDescriptor *)d {
    return d ? [[XeMTLNativeCommandQueue alloc] initWithDevice:self descriptor:d]:nil;
}
- (id<MTLCommandQueue>)newCommandQueueWithMaxCommandBufferCount:(NSUInteger)n {
    if (!n) return nil;
    MTLCommandQueueDescriptor *d=[MTLCommandQueueDescriptor new];
    d.maxCommandBufferCount=n;
    return [self newCommandQueueWithDescriptor:d];
}
- (id<MTLCommandQueue>)newCommandQueue { return [self newCommandQueueWithMaxCommandBufferCount:32]; }
- (id<MTLBuffer>)newBufferWithBytesNoCopy:(void *)p length:(NSUInteger)n options:(MTLResourceOptions)o deallocator:(XeFreeBytes)release {
    return p ? [self newXeBuffer:p length:n options:o deallocator:release]:nil;
}
- (id<MTLBuffer>)newXeBuffer:(void *)p length:(NSUInteger)n options:(MTLResourceOptions)o deallocator:(XeFreeBytes)release {
    if (!n || n>self.maxBufferLength || (p && (((uintptr_t)p|n)&4095)) || (o&MTLResourceStorageModeMask)==MTLResourceStorageModeMemoryless ||
        (p && (o&MTLResourceStorageModeMask)==MTLResourceStorageModePrivate)) return nil;
    XeNewResource args={};
    XeMTLNativeBuffer *b=[[XeMTLNativeBuffer alloc] initWithDevice:self pointer:p length:n options:o
        sysMemSize:(n+4095)&~4095ul vidMemSize:0 args:&args argsSize:sizeof(args) deallocator:release];
    if (!xeUsable(b)) return nil;
    if ((o&MTLResourceStorageModeMask)==MTLResourceStorageModePrivate)
        return b.storageMode==MTLStorageModePrivate ? b:nil;
    if (!b.contents || (p && b.contents!=p)) return nil;
    return b;
}
- (id<MTLBuffer>)newBufferWithLength:(NSUInteger)n options:(MTLResourceOptions)o {
    return [self newXeBuffer:NULL length:n options:o deallocator:nil];
}
- (id<MTLBuffer>)newBufferWithBytes:(const void *)p length:(NSUInteger)n options:(MTLResourceOptions)o {
    // A private allocation is initialized by a GPU blit, never a CPU copy.
    if (!p || (o&MTLResourceStorageModeMask)==MTLResourceStorageModePrivate) return nil;
    id<MTLBuffer> b=[self newBufferWithLength:n options:o];
    if (b) memcpy(b.contents,p,n);
    return b;
}
- (id<MTLBuffer>)newBufferWithIOSurface:(IOSurfaceRef)s {
    if (!s || !IOSurfaceGetBaseAddress(s) || IOSurfaceGetAllocSize(s)>self.maxBufferLength) return nil;
    XeNewResource args={};
    XeMTLNativeBuffer *b=[[XeMTLNativeBuffer alloc] initWithDevice:self iosurface:s args:&args argsSize:sizeof(args)];
    b.surfaceOwner=(__bridge id)s;
    return xeUsable(b) && args.type==0x82 ? b:nil;
}
- (id<MTLTexture>)newTextureWithDescriptor:(MTLTextureDescriptor *)d { return xeTexture(self,d,NULL,0); }
- (id<MTLTexture>)newTextureWithDescriptor:(MTLTextureDescriptor *)d iosurface:(IOSurfaceRef)s plane:(NSUInteger)p {
    return s ? xeTexture(self,d,s,p):nil;
}
- (id<MTLSamplerState>)newSamplerStateWithDescriptor:(MTLSamplerDescriptor *)d {
    if (!d || d.mipFilter!=MTLSamplerMipFilterNotMipmapped) return nil;
    return xeMakeSamplerOnDevice((id)self,d);
}
- (id<MTLDepthStencilState>)newDepthStencilStateWithDescriptor:(MTLDepthStencilDescriptor *)d {
    if (!d || d.depthCompareFunction>MTLCompareFunctionAlways) return nil;
    // Metal creates default Always/Keep descriptors lazily on access.
    BOOL equal=d.frontFaceStencil.stencilCompareFunction==MTLCompareFunctionEqual;
    for (unsigned i=0;i<2;i++) {
        MTLStencilDescriptor *f=i ? d.backFaceStencil:d.frontFaceStencil;
        if (!f && !equal) continue;
        if (f.stencilCompareFunction!=(equal ? MTLCompareFunctionEqual:MTLCompareFunctionAlways) ||
            (equal && (f.readMask&255)!=255) || f.stencilFailureOperation ||
            f.depthFailureOperation || f.depthStencilPassOperation) return nil;
    }
    return [[XeLiveDepth alloc] initWithXeDevice:(id)self descriptor:d];
}
- (id<MTLLibrary>)newLibraryWithData:(dispatch_data_t)data error:(NSError **)error {
    return xeOwned([XeMTLDevice xeNewLibraryWithData:data error:error],self);
}
- (id<MTLComputePipelineState>)newComputePipelineStateWithFunction:(id<MTLFunction>)fn error:(NSError **)error {
    return xeBuildPipeline((id)self,fn,nil,nil,0,error);
}
- (id<MTLRenderPipelineState>)newRenderPipelineStateWithDescriptor:(MTLRenderPipelineDescriptor *)desc error:(NSError **)error {
    return xeBuildPipeline((id)self,nil,nil,desc,0,error);
}
