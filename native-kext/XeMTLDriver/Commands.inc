// SPDX-License-Identifier: MIT
// Included after the pipeline implementations. The prototype has no Apple
// accelerator port, so keep device ownership independent of _MTLDevice.
@interface XePrototypeDevice : NSObject
@property const XeTransport *transport;
@end

@interface XeMTLCommandQueue : NSObject
@property XePrototypeDevice *owner;
@end
@interface XeMTLCommandBuffer : NSObject
@property XeMTLCommandQueue *queue;
@property BOOL active, invalid;
@property (copy) BOOL (^operation)(const XeTransport *);
@property MTLCommandBufferStatus result;
@end
@interface XeMTLBuffer : NSObject
@property void *pages;
@property NSUInteger capacity;
@property NSUInteger requested;
@end
@interface XeSampler : NSObject @end
@implementation XeSampler @end
@interface XeMTLTexture : NSObject
@property NSMutableData *rgba;
@property id backing;
@property MTLPixelFormat format;
@end

@implementation XeMTLBuffer
- (void)dealloc { free(_pages); }
- (void *)contents { return _pages; }
- (NSUInteger)length { return _requested; }
- (MTLStorageMode)storageMode { return MTLStorageModeShared; }
@end

@implementation XeMTLTexture
- (void)replaceRegion:(MTLRegion)r mipmapLevel:(NSUInteger)level withBytes:(const void *)src bytesPerRow:(NSUInteger)stride {
    if (!_rgba || !src || level || r.origin.x || r.origin.y || r.origin.z || r.size.depth != 1 ||
        r.size.width != 128 || r.size.height != 128 || stride < 512 || stride > NSUIntegerMax/128) return;
    for (unsigned y=0; y<128; y++)
        memcpy((uint8_t *)_rgba.mutableBytes+y*512,(const uint8_t *)src+y*stride,512);
}
- (IOSurfaceRef)iosurface { return (__bridge IOSurfaceRef)_backing; }
- (NSUInteger)iosurfacePlane { return 0; }
- (NSUInteger)width { return _rgba ? 128 : 256; }
- (NSUInteger)height { return _rgba ? 128 : 256; }
- (NSUInteger)depth { return 1; }
- (NSUInteger)sampleCount { return 1; }
- (NSUInteger)mipmapLevelCount { return 1; }
- (NSUInteger)arrayLength { return 1; }
- (MTLTextureType)textureType { return MTLTextureType2D; }
- (MTLPixelFormat)pixelFormat { return _format; }
- (MTLTextureUsage)usage { return _rgba ? MTLTextureUsageShaderRead : MTLTextureUsageRenderTarget; }
- (MTLStorageMode)storageMode { return MTLStorageModeShared; }
@end

@implementation XeMTLCommandQueue
- (id<MTLCommandBuffer>)commandBuffer {
    XeMTLCommandBuffer *cb = [XeMTLCommandBuffer new];
    cb.queue = self;
    return (id)cb;
}
- (id<MTLCommandBuffer>)commandBufferWithUnretainedReferences { return nil; }
- (void)addResidencySets:(const id<MTLResidencySet> __unsafe_unretained *)sets count:(NSUInteger)count {}
- (void)removeResidencySets:(const id<MTLResidencySet> __unsafe_unretained *)sets count:(NSUInteger)count {}
@end

@interface XeEncoder : NSObject
@property (weak) XeMTLCommandBuffer *cb;
- (BOOL)canEncode;
@end
@implementation XeEncoder
- (BOOL)canEncode {
    if (!_cb || !_cb.active || _cb.operation || _cb.result) {
        _cb.invalid = YES;
        return NO;
    }
    return YES;
}
- (void)endEncoding {
    if (!_cb.operation) _cb.invalid = YES;
    _cb.active = NO;
    _cb = nil;
}
@end

@interface XeMTLComputeCommandEncoder : XeEncoder @end
@implementation XeMTLComputeCommandEncoder {
    XeMTLComputePipelineState *_state;
    XeMTLBuffer *_buffers[3];
    NSUInteger _offsets[3];
}
- (void)setComputePipelineState:(id<MTLComputePipelineState>)p {
    if ([self canEncode] && [p isMemberOfClass:XeMTLComputePipelineState.class])
        _state = (XeMTLComputePipelineState *)p;
    else self.cb.invalid = YES;
}
- (void)setBuffer:(id<MTLBuffer>)b offset:(NSUInteger)o atIndex:(NSUInteger)i {
    if (![self canEncode] || i >= 3 || ![b isMemberOfClass:XeMTLBuffer.class] ||
        o % 4 || o >= b.length) { self.cb.invalid = YES; return; }
    _buffers[i] = (XeMTLBuffer *)b;
    _offsets[i] = o;
}
- (void)dispatchThreadgroups:(MTLSize)g threadsPerThreadgroup:(MTLSize)t {
    if (![self canEncode] || !_state || !_state->_kernel || !g.width || g.width > 65536 ||
        g.height != 1 || g.depth != 1 || t.width != 64 || t.height != 1 || t.depth != 1) {
        self.cb.invalid = YES;
        return;
    }
    for (unsigned i = 0; i < 3; ++i)
        if (_buffers[i].length - _offsets[i] < g.width * 256) { self.cb.invalid = YES; return; }
    // The command retains this encoder and its bindings until retirement.
    self.cb.operation = ^BOOL(const XeTransport *transport) {
        XeBinding bindings[3];
        for (unsigned i = 0; i < 3; i++)
            bindings[i] = (XeBinding){self->_buffers[i].contents, self->_buffers[i].capacity,
                                      self->_offsets[i]};
        return transport->compute && transport->compute(self->_state->_kernel, bindings, (unsigned)g.width);
    };
}
@end

@interface XeMTLRenderCommandEncoder : XeEncoder
@property XeMTLTexture *target;
@end
@implementation XeMTLRenderCommandEncoder {
    XeMTLRenderPipelineState *_state;
    XeMTLTexture *_source;
    XeSampler *_sampler;
    NSData *_vertex, *_clip;
}
- (void)setVertexBytes:(const void *)bytes length:(NSUInteger)n atIndex:(NSUInteger)i {
    if ([self canEncode] && !i && n==32 && bytes) _vertex=[NSData dataWithBytes:bytes length:n];
    else self.cb.invalid=YES;
}
- (void)setFragmentBytes:(const void *)bytes length:(NSUInteger)n atIndex:(NSUInteger)i {
    if ([self canEncode] && i==1 && n==16 && bytes) _clip=[NSData dataWithBytes:bytes length:n];
    else self.cb.invalid=YES;
}
- (void)setFragmentTexture:(id<MTLTexture>)t atIndex:(NSUInteger)i {
    if ([self canEncode] && !i && [t isMemberOfClass:XeMTLTexture.class] && ((XeMTLTexture *)t).rgba)
        _source=(XeMTLTexture *)t;
    else self.cb.invalid=YES;
}
- (void)setFragmentSamplerState:(id<MTLSamplerState>)s atIndex:(NSUInteger)i {
    if ([self canEncode] && !i && [s isMemberOfClass:XeSampler.class]) _sampler=(XeSampler *)s;
    else self.cb.invalid=YES;
}
- (void)setRenderPipelineState:(id<MTLRenderPipelineState>)p {
    if ([self canEncode] && [p isMemberOfClass:XeMTLRenderPipelineState.class])
        _state = (XeMTLRenderPipelineState *)p;
    else self.cb.invalid = YES;
}
- (void)drawPrimitives:(MTLPrimitiveType)type vertexStart:(NSUInteger)first vertexCount:(NSUInteger)n {
    if (![self canEncode] || !_state || !_state->_program || _state->_format != _target.format ||
        type != MTLPrimitiveTypeTriangle || first || n != 3) { self.cb.invalid = YES; return; }
    if (_state->_program->sampled != !!_source || !!_source != !!_sampler ||
        _state->_uniforms != !!_vertex || !!_vertex != !!_clip) { self.cb.invalid=YES; return; }
    XeMTLTexture *target = _target, *source = _source;
    NSData *vertex = _vertex, *clip = _clip;
    XeMTLRenderPipelineState *state = _state;
    self.cb.operation = ^BOOL(const XeTransport *transport) {
        return transport->render && transport->render(state->_program, IOSurfaceGetBaseAddress(target.iosurface),
                                                       target.format == MTLPixelFormatRGB10A2Unorm,
                                                       source.rgba.bytes, vertex.bytes, clip.bytes);
    };
}
@end

@implementation XeMTLCommandBuffer
- (id<MTLBlitCommandEncoder>)blitCommandEncoder { return nil; }
- (id<MTLParallelRenderCommandEncoder>)parallelRenderCommandEncoderWithDescriptor:(MTLRenderPassDescriptor *)d { return nil; }
- (id<MTLResourceStateCommandEncoder>)resourceStateCommandEncoder { return nil; }
- (BOOL)begin {
    if (_result || _active || _operation || _invalid) { _invalid = YES; return NO; }
    _active = YES;
    return YES;
}
- (id<MTLComputeCommandEncoder>)computeCommandEncoder {
    if (![self begin]) return nil;
    XeMTLComputeCommandEncoder *e = [XeMTLComputeCommandEncoder new];
    e.cb = self;
    return (id)e;
}
- (id<MTLRenderCommandEncoder>)renderCommandEncoderWithDescriptor:(MTLRenderPassDescriptor *)d {
    MTLRenderPassColorAttachmentDescriptor *a = d.colorAttachments[0];
    if (![a.texture isMemberOfClass:XeMTLTexture.class] || a.texture.usage != MTLTextureUsageRenderTarget || a.loadAction != MTLLoadActionLoad ||
        a.storeAction != MTLStoreActionStore || a.level || a.slice || a.depthPlane ||
        d.depthAttachment.texture || d.stencilAttachment.texture) { _invalid = YES; return nil; }
    for (unsigned i = 1; i < 8; i++)
        if (d.colorAttachments[i].texture) { _invalid = YES; return nil; }
    if (![self begin]) return nil;
    XeMTLRenderCommandEncoder *e = [XeMTLRenderCommandEncoder new];
    e.cb = self;
    e.target = (XeMTLTexture *)a.texture;
    return (id)e;
}
- (void)commit {
    @synchronized (self) {
        if (_result) return;
        _result = MTLCommandBufferStatusCommitted;
        const XeTransport *transport = _queue.owner.transport;
        BOOL ok = transport && !_active && !_invalid && _operation && _operation(transport);
        _operation = nil;
        _result = ok ? MTLCommandBufferStatusCompleted : MTLCommandBufferStatusError;
    }
}
// commit holds this monitor through the bounded hardware fence wait.
- (void)waitUntilCompleted { @synchronized (self) {} }
- (MTLCommandBufferStatus)status { @synchronized (self) { return _result; } }
- (NSError *)error {
    return self.status == MTLCommandBufferStatusError ?
        [NSError errorWithDomain:MTLCommandBufferErrorDomain code:MTLCommandBufferErrorInternal userInfo:nil] : nil;
}
@end

@implementation XePrototypeDevice
- (id<MTLSamplerState>)newSamplerStateWithDescriptor:(MTLSamplerDescriptor *)d {
    if (!d || !d.normalizedCoordinates || d.minFilter != MTLSamplerMinMagFilterNearest ||
        d.magFilter != MTLSamplerMinMagFilterNearest || d.mipFilter != MTLSamplerMipFilterNotMipmapped ||
        d.sAddressMode != MTLSamplerAddressModeClampToEdge || d.tAddressMode != MTLSamplerAddressModeClampToEdge ||
        d.maxAnisotropy != 1 || d.compareFunction != MTLCompareFunctionNever) return nil;
    return (id)[XeSampler new];
}
- (id<MTLTexture>)newTextureWithDescriptor:(MTLTextureDescriptor *)d {
    if (d.textureType != MTLTextureType2D || d.width!=128 || d.height!=128 || d.depth!=1 ||
        d.pixelFormat!=MTLPixelFormatRGBA8Unorm || d.usage!=MTLTextureUsageShaderRead ||
        d.storageMode!=MTLStorageModeShared || d.mipmapLevelCount!=1 || d.sampleCount!=1 || d.arrayLength!=1) return nil;
    XeMTLTexture *t=[XeMTLTexture new];
    t.format=d.pixelFormat;
    t.rgba=[NSMutableData dataWithLength:128*128*4];
    return (id)t;
}
- (id<MTLCommandQueue>)newCommandQueue {
    XeMTLCommandQueue *q = [XeMTLCommandQueue new];
    q.owner = self;
    return (id)q;
}
- (id<MTLBuffer>)newBufferWithLength:(NSUInteger)n options:(MTLResourceOptions)opts {
    if (!n || n > (1u << 24) || opts != MTLResourceStorageModeShared) return nil;
    size_t size = (n + 4095) & ~4095ull;
    void *ptr = NULL;
    if (posix_memalign(&ptr, 4096, size)) return nil;
    memset(ptr, 0, size);
    XeMTLBuffer *b = [XeMTLBuffer new];
    if (!b) { free(ptr); return nil; }
    b.pages = ptr;
    b.capacity = size;
    b.requested = n;
    return (id)b;
}
- (id<MTLTexture>)newTextureWithDescriptor:(MTLTextureDescriptor *)d iosurface:(IOSurfaceRef)s plane:(NSUInteger)plane {
    BOOL tile = d.pixelFormat == MTLPixelFormatRGB10A2Unorm;
    if (!s || plane || IOSurfaceGetPlaneCount(s) || IOSurfaceGetWidth(s) != 256 ||
        IOSurfaceGetHeight(s) != 256 || IOSurfaceGetBytesPerRow(s) != 1024 ||
        IOSurfaceGetBytesPerElement(s) != 4 || IOSurfaceGetAllocSize(s) < 262144 ||
        IOSurfaceGetPixelFormat(s) != (tile ? 0 : 0x42475241) ||
        (!tile && d.pixelFormat != MTLPixelFormatBGRA8Unorm) ||
        d.width != 256 || d.height != 256 || d.textureType != MTLTextureType2D ||
        d.arrayLength != 1 || d.depth != 1 || d.mipmapLevelCount != 1 || d.sampleCount != 1 ||
        d.usage != MTLTextureUsageRenderTarget || d.storageMode != MTLStorageModeShared) return nil;
    XeMTLTexture *t = [XeMTLTexture new];
    t.backing = (__bridge id)s;
    t.format = d.pixelFormat;
    return (id)t;
}
- (id<MTLLibrary>)newLibraryWithData:(dispatch_data_t)data error:(NSError **)error {
    return [XeMTLDevice xeNewLibraryWithData:data error:error];
}
- (id<MTLComputePipelineState>)newComputePipelineStateWithFunction:(id<MTLFunction>)fn error:(NSError **)error {
    return [XeMTLDevice xeNewComputePipelineStateWithFunction:fn error:error];
}
- (id<MTLRenderPipelineState>)newRenderPipelineStateWithDescriptor:(MTLRenderPipelineDescriptor *)desc error:(NSError **)error {
    return [XeMTLDevice xeNewRenderPipelineStateWithDescriptor:desc error:error];
}
@end
