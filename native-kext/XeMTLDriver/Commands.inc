// SPDX-License-Identifier: MIT
// Included after the pipeline implementations. The prototype has no Apple
// accelerator port, so keep device ownership independent of _MTLDevice.
#include "Events.inc"
@interface XePrototypeDevice : NSObject
@property const XeTransport *transport;
@end

@interface XeMTLCommandQueue : NSObject
@property XePrototypeDevice *owner;
@property dispatch_queue_t worker;
@end
@interface XeMTLCommandBuffer : NSObject
@property XeMTLCommandQueue *queue;
@property dispatch_group_t completion;
@property NSMutableArray *handlers;
@property XeSharedEvent *event;
@property uint64_t signal;
@property BOOL active, invalid;
@property (copy) BOOL (^operation)(const XeTransport *);
@property MTLCommandBufferStatus result;
@end
@interface XeMTLBuffer : NSObject
@property void *pages;
@property NSUInteger capacity;
@property NSUInteger requested;
@end
@interface XeSampler : NSObject
@end
@implementation XeSampler
@end
@interface XeMTLTexture : NSObject
@property NSMutableData *rgba, *z;
@property MTLTextureUsage usage;
@property id backing;
@property MTLPixelFormat format;
@end

@implementation XeMTLBuffer
- (void)dealloc {
    free(_pages);
}
- (void *)contents {
    return _pages;
}
- (NSUInteger)length {
    return _requested;
}
- (MTLStorageMode)storageMode {
    return MTLStorageModeShared;
}
@end

@implementation XeMTLTexture
- (void)replaceRegion:(MTLRegion)r
          mipmapLevel:(NSUInteger)level
            withBytes:(const void *)src
          bytesPerRow:(NSUInteger)stride {
    if (!_rgba || !src || level || r.origin.x || r.origin.y || r.origin.z || r.size.depth != 1 ||
        r.size.width != 128 || r.size.height != 128 || stride < 512 || stride > NSUIntegerMax / 128)
        return;
    for (unsigned y = 0; y < 128; y++)
        memcpy((uint8_t *)_rgba.mutableBytes + y * 512, (const uint8_t *)src + y * stride, 512);
}
- (IOSurfaceRef)iosurface {
    return (__bridge IOSurfaceRef)_backing;
}
- (NSUInteger)iosurfacePlane {
    return 0;
}
- (NSUInteger)width {
    return _rgba ? 128 : 256;
}
- (NSUInteger)height {
    return _rgba ? 128 : 256;
}
- (NSUInteger)depth {
    return 1;
}
- (NSUInteger)sampleCount {
    return 1;
}
- (NSUInteger)mipmapLevelCount {
    return 1;
}
- (NSUInteger)arrayLength {
    return 1;
}
- (MTLTextureType)textureType {
    return MTLTextureType2D;
}
- (MTLPixelFormat)pixelFormat {
    return _format;
}

- (MTLStorageMode)storageMode {
    return _z ? MTLStorageModePrivate : MTLStorageModeShared;
}
@end

@implementation XeMTLCommandQueue
- (id<MTLCommandBuffer>)commandBuffer {
    XeMTLCommandBuffer *cb = [XeMTLCommandBuffer new];
    cb.queue = self;
    cb.handlers = [NSMutableArray array];
    cb.completion = dispatch_group_create();
    return (id)cb;
}
- (id<MTLCommandBuffer>)commandBufferWithUnretainedReferences {
    return nil;
}
- (void)addResidencySets:(const id<MTLResidencySet> __unsafe_unretained *)sets count:(NSUInteger)count {
}
- (void)removeResidencySets:(const id<MTLResidencySet> __unsafe_unretained *)sets count:(NSUInteger)count {
}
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

@interface XeMTLComputeCommandEncoder : XeEncoder
@end
@implementation XeMTLComputeCommandEncoder {
    XeMTLComputePipelineState *_state;
    XeMTLBuffer *_buffers[3];
    NSUInteger _offsets[3], _slm;
    XeMTLTexture *_storage;
}
- (void)setThreadgroupMemoryLength:(NSUInteger)n atIndex:(NSUInteger)i {
    if (![self canEncode] || i || n % 16 || n > 768)
        self.cb.invalid = YES;
    else
        _slm = n;
}
- (void)setTexture:(id<MTLTexture>)t atIndex:(NSUInteger)i {
    if (![self canEncode] || i || ![t isMemberOfClass:XeMTLTexture.class] ||
        t.usage != MTLTextureUsageShaderWrite || t.pixelFormat != MTLPixelFormatBGRA8Unorm)
        self.cb.invalid = YES;
    else
        _storage = (XeMTLTexture *)t;
}
- (void)setComputePipelineState:(id<MTLComputePipelineState>)p {
    if ([self canEncode] && [p isMemberOfClass:XeMTLComputePipelineState.class])
        _state = (XeMTLComputePipelineState *)p;
    else
        self.cb.invalid = YES;
}
- (void)setBuffer:(id<MTLBuffer>)b offset:(NSUInteger)o atIndex:(NSUInteger)i {
    if (![self canEncode] || i >= 3 || ![b isMemberOfClass:XeMTLBuffer.class] || o % 4 || o >= b.length) {
        self.cb.invalid = YES;
        return;
    }
    _buffers[i] = (XeMTLBuffer *)b;
    _offsets[i] = o;
}
- (void)dispatchThreadgroups:(MTLSize)g threadsPerThreadgroup:(MTLSize)t {
    const nm_intel_cs_binary_t *k = _state ? _state->_kernel : NULL;
    if (![self canEncode] || !k || !g.width || g.width > 65536 || g.depth != 1 ||
        g.height != (_storage ? 256 : 1) || t.width != k->local_size[0] || t.height != 1 || t.depth != 1 ||
        !!_storage != !k->num_buffers || (_storage && g.width != 8) ||
        (_slm && (!k->shared_bytes || k->shared_bytes + _slm > 1024))) {
        self.cb.invalid = YES;
        return;
    }
    if (!_storage)
        for (unsigned i = 0; i < 3; i++) {
            if (k->shared_bytes && i == 1) continue;
            NSUInteger required = g.width * (k->shared_bytes && i == 2 ? 4 : 256);
            if (_buffers[i].length - _offsets[i] < required) {
                self.cb.invalid = YES;
                return;
            }
        }
    self.cb.operation = ^BOOL(const XeTransport *transport) {
        XeBinding bindings[3] = {};
        if (self->_storage)
            bindings[0] = (XeBinding){IOSurfaceGetBaseAddress(self->_storage.iosurface), 262144, 0};
        else
            for (unsigned i = 0, j = 0; i < 3; i++) {
                if (k->shared_bytes && i == 1) continue;
                bindings[j++] =
                    (XeBinding){self->_buffers[i].contents, self->_buffers[i].capacity, self->_offsets[i]};
            }
        // A dispatch owns its allocation size. Do not mutate the cached PSO.
        nm_intel_cs_binary_t dispatch = *self->_state->_kernel;
        dispatch.shared_bytes += (uint32_t)self->_slm;
        return transport->compute && transport->compute(&dispatch, bindings, (unsigned)g.width);
    };
}
@end

#include "Render.inc"

@implementation XeMTLCommandBuffer
- (id<MTLBlitCommandEncoder>)blitCommandEncoder {
    return nil;
}
- (id<MTLParallelRenderCommandEncoder>)parallelRenderCommandEncoderWithDescriptor:
    (MTLRenderPassDescriptor *)d {
    return nil;
}
- (id<MTLResourceStateCommandEncoder>)resourceStateCommandEncoder {
    return nil;
}
- (BOOL)begin {
    if (_result || _active || _operation || _invalid) {
        _invalid = YES;
        return NO;
    }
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
    if (![a.texture isMemberOfClass:XeMTLTexture.class] || a.texture.usage != MTLTextureUsageRenderTarget ||
        a.loadAction != MTLLoadActionLoad || a.storeAction != MTLStoreActionStore || a.level || a.slice ||
        a.depthPlane || d.stencilAttachment.texture) {
        _invalid = YES;
        return nil;
    }
    MTLRenderPassColorAttachmentDescriptor *b = d.colorAttachments[1];
    MTLRenderPassDepthAttachmentDescriptor *z = d.depthAttachment;
    if (!!b.texture != !!z.texture ||
        (b.texture &&
         (![b.texture isMemberOfClass:XeMTLTexture.class] ||
          ![z.texture isMemberOfClass:XeMTLTexture.class] ||
          a.texture.pixelFormat != MTLPixelFormatBGRA8Unorm ||
          b.texture.pixelFormat != a.texture.pixelFormat || b.texture.iosurface == a.texture.iosurface ||
          b.texture.usage != MTLTextureUsageRenderTarget || b.loadAction != MTLLoadActionLoad ||
          b.storeAction != MTLStoreActionStore || b.level || b.slice || b.depthPlane ||
          z.texture.pixelFormat != MTLPixelFormatDepth32Float || z.loadAction != MTLLoadActionClear ||
          z.clearDepth != 1.0 || z.storeAction != MTLStoreActionStore || z.level || z.slice ||
          z.depthPlane))) {
        _invalid = YES;
        return nil;
    }
    for (unsigned i = 2; i < 8; i++)
        if (d.colorAttachments[i].texture) {
            _invalid = YES;
            return nil;
        }
    if (![self begin]) return nil;
    XeMTLRenderCommandEncoder *e = [XeMTLRenderCommandEncoder new];
    e.cb = self;
    e.second = (XeMTLTexture *)b.texture;
    e.depth = (XeMTLTexture *)z.texture;
    e.target = (XeMTLTexture *)a.texture;
    return (id)e;
}
- (void)addCompletedHandler:(MTLCommandBufferHandler)handler {
    @synchronized(self) {
        if (!_result && handler) [_handlers addObject:[handler copy]];
    }
}
- (void)encodeSignalEvent:(id<MTLEvent>)event value:(uint64_t)value {
    if (_active || _result || _event || !_operation || ![event isMemberOfClass:XeSharedEvent.class]) {
        _invalid = YES;
        return;
    }
    _event = (XeSharedEvent *)event;
    _signal = value;
}
- (void)commit {
    @synchronized(self) {
        if (_result) return;
        BOOL (^operation)(const XeTransport *) = _operation;
        _operation = nil;
        BOOL valid = _queue.owner.transport && !_active && !_invalid && operation;
        _result = valid ? MTLCommandBufferStatusCommitted : MTLCommandBufferStatusError;
        dispatch_group_async(_completion, _queue.worker, ^{
            BOOL ok = valid && operation(self.queue.owner.transport);
            @synchronized(self) {
                self.result = ok ? MTLCommandBufferStatusCompleted : MTLCommandBufferStatusError;
                if (ok) self.event.signaledValue = self.signal;
            }
            for (MTLCommandBufferHandler handler in self.handlers)
                handler((id)self);
            [self.handlers removeAllObjects];
        });
    }
}
- (void)waitUntilCompleted {
    dispatch_group_wait(_completion, DISPATCH_TIME_FOREVER);
}
- (MTLCommandBufferStatus)status {
    @synchronized(self) {
        return _result;
    }
}
- (NSError *)error {
    return self.status == MTLCommandBufferStatusError ? [NSError errorWithDomain:MTLCommandBufferErrorDomain
                                                                            code:MTLCommandBufferErrorInternal
                                                                        userInfo:nil]
                                                      : nil;
}
@end

@implementation XePrototypeDevice
- (id<MTLSharedEvent>)newSharedEvent {
    return (id)[XeSharedEvent new];
}
- (id<MTLDepthStencilState>)newDepthStencilStateWithDescriptor:(MTLDepthStencilDescriptor *)d {
    if (d.depthCompareFunction != MTLCompareFunctionLess || !d.depthWriteEnabled) return nil;
    for (unsigned i = 0; i < 2; i++) {
        MTLStencilDescriptor *face = i ? d.backFaceStencil : d.frontFaceStencil;
        if (face && (face.stencilCompareFunction != MTLCompareFunctionAlways ||
                     face.stencilFailureOperation != MTLStencilOperationKeep ||
                     face.depthFailureOperation != MTLStencilOperationKeep ||
                     face.depthStencilPassOperation != MTLStencilOperationKeep))
            return nil;
    }
    return (id)[XeMTLDepthStencilState new];
}
- (id<MTLSamplerState>)newSamplerStateWithDescriptor:(MTLSamplerDescriptor *)d {
    if (!d || !d.normalizedCoordinates || d.minFilter != MTLSamplerMinMagFilterNearest ||
        d.magFilter != MTLSamplerMinMagFilterNearest || d.mipFilter != MTLSamplerMipFilterNotMipmapped ||
        d.sAddressMode != MTLSamplerAddressModeClampToEdge ||
        d.tAddressMode != MTLSamplerAddressModeClampToEdge || d.maxAnisotropy != 1 ||
        d.compareFunction != MTLCompareFunctionNever)
        return nil;
    return (id)[XeSampler new];
}
- (id<MTLTexture>)newTextureWithDescriptor:(MTLTextureDescriptor *)d {
    if (d.pixelFormat == MTLPixelFormatDepth32Float && d.textureType == MTLTextureType2D && d.width == 256 &&
        d.height == 256 && d.depth == 1 && d.mipmapLevelCount == 1 && d.sampleCount == 1 &&
        d.arrayLength == 1 && d.usage == MTLTextureUsageRenderTarget &&
        d.storageMode == MTLStorageModePrivate) {
        XeMTLTexture *t = [XeMTLTexture new];
        t.z = [NSMutableData dataWithLength:262144];
        t.format = d.pixelFormat;
        t.usage = d.usage;
        return (id)t;
    }
    if (d.textureType != MTLTextureType2D || d.width != 128 || d.height != 128 || d.depth != 1 ||
        d.pixelFormat != MTLPixelFormatRGBA8Unorm || d.usage != MTLTextureUsageShaderRead ||
        d.storageMode != MTLStorageModeShared || d.mipmapLevelCount != 1 || d.sampleCount != 1 ||
        d.arrayLength != 1)
        return nil;
    XeMTLTexture *t = [XeMTLTexture new];
    t.format = d.pixelFormat;
    t.usage = d.usage;
    t.rgba = [NSMutableData dataWithLength:128 * 128 * 4];
    return (id)t;
}
- (id<MTLCommandQueue>)newCommandQueue {
    XeMTLCommandQueue *q = [XeMTLCommandQueue new];
    q.owner = self;
    q.worker = dispatch_queue_create("org.hacktion.XeMTL.queue", DISPATCH_QUEUE_SERIAL);
    return (id)q;
}
- (id<MTLBuffer>)newBufferWithLength:(NSUInteger)n options:(MTLResourceOptions)opts {
    if (!n || n > (1u << 24) || opts != MTLResourceStorageModeShared) return nil;
    size_t size = (n + 4095) & ~4095ull;
    void *ptr = NULL;
    if (posix_memalign(&ptr, 4096, size)) return nil;
    memset(ptr, 0, size);
    XeMTLBuffer *b = [XeMTLBuffer new];
    if (!b) {
        free(ptr);
        return nil;
    }
    b.pages = ptr;
    b.capacity = size;
    b.requested = n;
    return (id)b;
}
- (id<MTLTexture>)newTextureWithDescriptor:(MTLTextureDescriptor *)d
                                 iosurface:(IOSurfaceRef)s
                                     plane:(NSUInteger)plane {
    BOOL tile = d.pixelFormat == MTLPixelFormatRGB10A2Unorm;
    if (!s || plane || IOSurfaceGetPlaneCount(s) || IOSurfaceGetWidth(s) != 256 ||
        IOSurfaceGetHeight(s) != 256 || IOSurfaceGetBytesPerRow(s) != 1024 ||
        IOSurfaceGetBytesPerElement(s) != 4 || IOSurfaceGetAllocSize(s) < 262144 ||
        IOSurfaceGetPixelFormat(s) != (tile ? 0 : 0x42475241) ||
        (!tile && d.pixelFormat != MTLPixelFormatBGRA8Unorm) || d.width != 256 || d.height != 256 ||
        d.textureType != MTLTextureType2D || d.arrayLength != 1 || d.depth != 1 || d.mipmapLevelCount != 1 ||
        d.sampleCount != 1 ||
        (d.usage != MTLTextureUsageRenderTarget && d.usage != MTLTextureUsageShaderWrite) ||
        d.storageMode != MTLStorageModeShared)
        return nil;
    XeMTLTexture *t = [XeMTLTexture new];
    t.backing = (__bridge id)s;
    t.format = d.pixelFormat;
    t.usage = d.usage;
    return (id)t;
}
- (id<MTLLibrary>)newLibraryWithData:(dispatch_data_t)data error:(NSError **)error {
    return [XeMTLDevice xeNewLibraryWithData:data error:error];
}
- (id<MTLComputePipelineState>)newComputePipelineStateWithFunction:(id<MTLFunction>)fn
                                                             error:(NSError **)error {
    return [XeMTLDevice xeNewComputePipelineStateWithFunction:fn error:error];
}
- (id<MTLRenderPipelineState>)newRenderPipelineStateWithDescriptor:(MTLRenderPipelineDescriptor *)desc
                                                             error:(NSError **)error {
    return [XeMTLDevice xeNewRenderPipelineStateWithDescriptor:desc error:error];
}
@end
