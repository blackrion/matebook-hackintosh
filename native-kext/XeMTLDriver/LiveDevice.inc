// SPDX-License-Identifier: MIT
+ (instancetype)allocWithZone:(NSZone *)zone {
    return xeLiveEnabled() ? [super allocWithZone:zone]:nil;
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
    if (d.mipFilter!=MTLSamplerMipFilterNotMipmapped) return nil;
    XeMTLSamplerState *s=(id)xeMakeSampler(d);
    s.device=(id)self;
    return s;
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
    XeLiveDepth *state=[XeLiveDepth new];
    state.device=(id)self;
    state.descriptor=d;
    return state;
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
