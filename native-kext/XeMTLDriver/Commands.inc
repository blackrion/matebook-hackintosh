// SPDX-License-Identifier: MIT
// Included after the pipeline implementations. The prototype has no Apple
// accelerator port, so keep device ownership independent of _MTLDevice.
#include "Events.inc"
#import <os/signpost.h>
#include <stdatomic.h>

static os_log_t commandLog;
static atomic_uint_fast64_t nextCommand = 1;
@interface XePrototypeDevice : NSObject
@property const XeTransport *transport;
@property NSUInteger resident;
- (void)releaseBytes:(NSUInteger)n;
@end

@interface XeMTLCommandQueue : NSObject
@property XePrototypeDevice *owner;
@property dispatch_queue_t worker;
@property BOOL revoked;
@end
@interface XeFence : NSObject
@property id<MTLDevice> device;
@property (copy) NSString *label;
@end
@implementation XeFence
@end
@class XeMTLRenderCommandEncoder;
@interface XeMTLCommandBuffer : NSObject {
@public
    os_signpost_id_t _traceID;
}
@property XeFence *fence;
@property XeMTLRenderCommandEncoder *producer;
@property XeMTLCommandQueue *queue;
@property dispatch_group_t completion;
@property NSMutableArray *handlers;
@property XeSharedEvent *event, *dependency;
@property uint64_t threshold;
@property uint64_t signal;
@property BOOL active, invalid;
@property (copy) BOOL (^operation)(const XeTransport *);
@property MTLCommandBufferStatus result;
@property NSError *failure;
@property BOOL cancelled;
@property XeTimes timing;
@end
#include "Heap.inc"
@interface XeMTLBuffer : XeAllocation
@property void *pages;
@property (copy) void (^releasePages)(void *, NSUInteger);
@property NSUInteger capacity;
@property NSUInteger requested;
// One reflected argument record per buffer. Residency retains both resources
// through completion. Weak identity checks prevent mismatched slot imports.
@property (weak) XeMTLBuffer *argSource, *argDestination;
@property NSUInteger argOffset;
@end
@interface XeMTLSamplerState : NSObject <MTLSamplerState>
@property(nonatomic,strong) id<MTLDevice> device;
@property(nonatomic,strong) NSString *label;
@property BOOL linearMip, linear, reflectedOnly;
@property nm_sampler descriptor;
@end
@implementation XeMTLSamplerState
- (MTLResourceID)gpuResourceID { return (MTLResourceID){}; }
@end
// 25G342 render-pass attachments require this implementation protocol.
// Its directly declared selector has encoding @24@0:8Q16 in the DSC.
@protocol MTLTextureImplementation
- (NSString *)formattedDescription:(NSUInteger)indent;
@end
@interface XeMTLTexture : XeAllocation <MTLTextureImplementation>
@property void *linear;
@property NSMutableData *rgba, *z;
@property NSUInteger side, plane, pitch, planeOffset;
@property unsigned video;
@property unsigned layers;
@property BOOL multisample;
@property MTLTextureUsage usage;
@property id backing;
@property MTLPixelFormat format;
@end

@implementation XeMTLBuffer
- (void)dealloc {
    if (_releasePages) _releasePages(_pages,_requested);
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

#include "Arguments.inc"
@implementation XeMTLTexture
- (NSString *)formattedDescription:(NSUInteger)indent {
    return [NSString stringWithFormat:@"%*s<XeMTLTexture %lux%lux%lu format=%lu samples=%lu>",
            (int)MIN(indent, 128u), "", self.width, self.height, self.depth,
            self.pixelFormat, self.sampleCount];
}

- (void)transfer:(void *)ptr row:(NSUInteger)stride region:(MTLRegion)r level:(NSUInteger)level
           slice:(NSUInteger)slice image:(NSUInteger)image write:(BOOL)write {
    if (!_linear || !ptr || level || slice>=(_layers==6 ? 6 : self.arrayLength) || r.origin.z>=self.depth ||
        !r.size.depth || r.size.depth>self.depth-r.origin.z ||
        r.origin.x>=_side || r.origin.y>=_side || r.size.width>_side-r.origin.x ||
        r.size.height>_side-r.origin.y || stride<4*r.size.width || stride>NSUIntegerMax/_side) return;
    if (r.size.depth>1 && (image<stride*r.size.height || image>NSUIntegerMax/r.size.depth)) return;
    for (NSUInteger z=0;z<r.size.depth;++z) for (NSUInteger y=0;y<r.size.height;++y) {
        void *gpu=(uint32_t *)_linear+((slice+r.origin.z+z)*_side+r.origin.y+y)*_side+r.origin.x;
        void *cpu=(uint8_t *)ptr+z*image+y*stride;
        memcpy(write ? gpu : cpu,write ? cpu : gpu,4*r.size.width);
    }
}
- (void)getBytes:(void *)p bytesPerRow:(NSUInteger)b bytesPerImage:(NSUInteger)i
      fromRegion:(MTLRegion)r mipmapLevel:(NSUInteger)m slice:(NSUInteger)s {
    [self transfer:p row:b region:r level:m slice:s image:i write:NO];
}
- (void)getBytes:(void *)p bytesPerRow:(NSUInteger)b fromRegion:(MTLRegion)r mipmapLevel:(NSUInteger)m {
    [self transfer:p row:b region:r level:m slice:0 image:0 write:NO];
}
- (void)replaceRegion:(MTLRegion)r mipmapLevel:(NSUInteger)m slice:(NSUInteger)s
            withBytes:(const void *)p bytesPerRow:(NSUInteger)b bytesPerImage:(NSUInteger)i {
    [self transfer:(void *)p row:b region:r level:m slice:s image:i write:YES];
}
- (void)replaceRegion:(MTLRegion)r
          mipmapLevel:(NSUInteger)level
            withBytes:(const void *)src
          bytesPerRow:(NSUInteger)stride {
    if (_linear) { [self transfer:(void *)src row:stride region:r level:level slice:0 image:0 write:YES]; return; }
    if (!_rgba || !src || level >= self.mipmapLevelCount) return;
    NSUInteger n = _side >> level, row = n * (_format == MTLPixelFormatRGBA16Float ? 8 : 4);
    if (r.origin.x || r.origin.y || r.origin.z || r.size.depth != 1 ||
        r.size.width != n || r.size.height != n || stride < row || stride > NSUIntegerMax / n)
        return;
    for (unsigned y = 0; y < n; y++)
        memcpy((uint8_t *)_rgba.mutableBytes + (level ? 32768 : 0) + y * row, (const uint8_t *)src + y * stride, row);
}
- (IOSurfaceRef)iosurface {
    return (__bridge IOSurfaceRef)_backing;
}
- (NSUInteger)iosurfacePlane {
    return _plane;
}
- (NSUInteger)width {
    return _side ?: 256;
}
- (NSUInteger)height {
    return _side ?: 256;
}
- (NSUInteger)depth {
    return _layers==8 ? 8 : 1;
}
- (NSUInteger)sampleCount {
    return _multisample ? 4 : 1;
}
- (NSUInteger)mipmapLevelCount {
    return _side == 64 && _rgba && _format == MTLPixelFormatRGBA16Float ? 2 : 1;
}
- (NSUInteger)arrayLength {
    return _linear && _side==128 ? 4 : 1;
}
- (MTLTextureType)textureType {
    if (_layers) return _layers==6 ? MTLTextureTypeCube : MTLTextureType3D;
    if (self.arrayLength==4) return MTLTextureType2DArray;
    return _multisample ? MTLTextureType2DMultisample : MTLTextureType2D;
}
- (MTLPixelFormat)pixelFormat {
    return _format;
}

- (MTLStorageMode)storageMode {
    return _z || _multisample ? MTLStorageModePrivate : MTLStorageModeShared;
}
@end

@implementation XeMTLCommandQueue
- (void)xeRevoke { self.revoked=YES; }
+ (void)initialize {
    if (self != XeMTLCommandQueue.class) return;
    // xctrace's stock Logging template has an empty Dynamic Subsystems list.
    // Allow explicit recording with --env without changing global log settings.
    const char *trace = getenv("XE_TRACE_COMMANDS");
    commandLog = trace && !strcmp(trace, "1")
        ? os_log_create("org.hacktion.XeMTLDriver", "Commands")
        : os_log_create("org.hacktion.XeMTLDriver", OS_LOG_CATEGORY_DYNAMIC_TRACING);
}
- (id<MTLCommandBuffer>)commandBuffer {
    XeMTLCommandBuffer *cb = [XeMTLCommandBuffer new];
    cb.queue = self;
    cb.handlers = [NSMutableArray array];
    cb.completion = dispatch_group_create();
    if (os_signpost_enabled(commandLog)) {
        cb->_traceID = atomic_fetch_add_explicit(&nextCommand, 1, memory_order_relaxed);
        os_signpost_event_emit(commandLog, cb->_traceID, "Created", "cb=%{public}llu", cb->_traceID);
    }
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

#include "ReflectedBindings.inc"
@interface XeEncoder : NSObject {
@protected
    XeReflectedBindings *_bound;
}
@property (weak) XeMTLCommandBuffer *cb;
- (BOOL)canEncode;
@end
@implementation XeEncoder
- (void)bindBuffer:(id<MTLBuffer>)b offset:(NSUInteger)o slot:(NSUInteger)i stage:(unsigned)s {
    if (![self canEncode] || i>=31 || ![b isMemberOfClass:XeMTLBuffer.class] || o%4 || o>=b.length) {
        self.cb.invalid=YES; return;
    }
    _bound->buffers[s][i]=(id)b;
    _bound->constants[s][i]=nil;
    _bound->offsets[s][i]=o;
}
- (void)bindBytes:(const void *)bytes length:(NSUInteger)n slot:(NSUInteger)i stage:(unsigned)s {
    if (!_bound || ![self canEncode] || i>=31 || !bytes || !n || n>4096) {
        self.cb.invalid=YES; return;
    }
    _bound->buffers[s][i]=nil;
    _bound->constants[s][i]=[NSData dataWithBytes:bytes length:n];
    _bound->offsets[s][i]=0;
}
- (void)bindTexture:(id<MTLTexture>)t slot:(NSUInteger)i stage:(unsigned)s {
    if (!_bound || ![self canEncode] || i>=16 || ![t isMemberOfClass:XeMTLTexture.class])
        self.cb.invalid=YES;
    else _bound->textures[s][i]=(id)t;
}
- (void)bindSampler:(id<MTLSamplerState>)v slot:(NSUInteger)i stage:(unsigned)s {
    if (!_bound || ![self canEncode] || i>=16 || ![v isMemberOfClass:XeMTLSamplerState.class])
        self.cb.invalid=YES;
    else _bound->samplers[s][i]=(id)v;
}
- (BOOL)canEncode {
    if (!_cb || !_cb.active || _cb.operation || _cb.result || _cb.invalid || _cb.cancelled) {
        _cb.invalid = YES;
        return NO;
    }
    return YES;
}
- (void)endEncoding {
    XeMTLCommandBuffer *cb=_cb;
    @synchronized(cb) {
        if (!_cb || cb.result) return;
        if (!cb.operation) cb.invalid=YES;
        cb.active=NO;
        _cb=nil;
    }
}
@end

@interface XeMTLComputeCommandEncoder : XeEncoder
@end
@implementation XeMTLComputeCommandEncoder {
    XeTable *_table;
    XeMTLComputePipelineState *_state;
    XeMTLBuffer *_buffers[3], *_resident[2];
    NSUInteger _offsets[3], _slm;
    XeMTLTexture *_storage;
    XeMTLBuffer *_indirect;
    NSUInteger _argumentOffset;
}
- (void)useResource:(id<MTLResource>)resource usage:(MTLResourceUsage)usage {
    if (![self canEncode] || ![resource isMemberOfClass:XeMTLBuffer.class] ||
        (usage!=MTLResourceUsageRead && usage!=MTLResourceUsageWrite)) self.cb.invalid=YES;
    else _resident[usage==MTLResourceUsageWrite]=(id)resource;
}
- (void)setThreadgroupMemoryLength:(NSUInteger)n atIndex:(NSUInteger)i {
    if (![self canEncode] || i || n % 16 || n > 768)
        self.cb.invalid = YES;
    else
        _slm = n;
}
- (void)setBytes:(const void *)bytes length:(NSUInteger)n atIndex:(NSUInteger)i {
    [self bindBytes:bytes length:n slot:i stage:2];
}
- (void)setSamplerState:(id<MTLSamplerState>)v atIndex:(NSUInteger)i {
    [self bindSampler:v slot:i stage:2];
}
- (void)setTexture:(id<MTLTexture>)t atIndex:(NSUInteger)i {
    if (_bound) return [self bindTexture:t slot:i stage:2];
    if (![self canEncode] || i || ![t isMemberOfClass:XeMTLTexture.class] ||
        !(t.usage & MTLTextureUsageShaderWrite) || t.pixelFormat != MTLPixelFormatBGRA8Unorm)
        self.cb.invalid = YES;
    else
        _storage = (XeMTLTexture *)t;
}
- (void)setComputePipelineState:(id<MTLComputePipelineState>)p {
    if ([self canEncode] && [p isMemberOfClass:XeMTLComputePipelineState.class])
        {
        _state = (XeMTLComputePipelineState *)p;
        _bound = _state->_generic ? [XeReflectedBindings new] : nil;
    }
    else
        self.cb.invalid = YES;
}
- (void)setBuffer:(id<MTLBuffer>)b offset:(NSUInteger)o atIndex:(NSUInteger)i {
    if (_bound) return [self bindBuffer:b offset:o slot:i stage:2];
    if (![self canEncode] || i >= 3 || ![b isMemberOfClass:XeMTLBuffer.class] || o % 4 || o >= b.length) {
        self.cb.invalid = YES;
        return;
    }
    _buffers[i] = (XeMTLBuffer *)b;
    _offsets[i] = o;
}
- (void)setVisibleFunctionTable:(id<MTLVisibleFunctionTable>)table atBufferIndex:(NSUInteger)i {
    if (![self canEncode] || i!=3 || (table && ![table isMemberOfClass:XeTable.class]))
        self.cb.invalid=YES;
    else _table=(id)table;
}
- (void)dispatchThreadgroupsWithIndirectBuffer:(id<MTLBuffer>)b indirectBufferOffset:(NSUInteger)o
                        threadsPerThreadgroup:(MTLSize)t {
    if (![b isMemberOfClass:XeMTLBuffer.class] || o%4 || o>b.length || b.length-o<12 ||
        !_state || !_state->_array || _state->_layers) { self.cb.invalid=YES; return; }
    _indirect=(id)b;
    _argumentOffset=o;
    [self dispatchThreadgroups:MTLSizeMake(4,128,4) threadsPerThreadgroup:t];
}
- (void)dispatchThreadgroups:(MTLSize)g threadsPerThreadgroup:(MTLSize)t {
    if (_bound) {
        if (![self canEncode] || _slm || _indirect || _table || t.width!=32 || t.height!=1 || t.depth!=1 ||
            !g.width || !g.height || !g.depth || g.width>65535 || g.height>65535 || g.depth>65535) {
            self.cb.invalid=YES; return;
        }
        _bound->bindings.groups[0]=(unsigned)g.width;
        _bound->bindings.groups[1]=(unsigned)g.height;
        _bound->bindings.groups[2]=(unsigned)g.depth;
        self.cb.operation=^BOOL(const XeTransport *tr) {
            return [self->_bound execute:self->_state->_generic transport:tr];
        };
        return;
    }
    if (_table || (_state && _state->_entry)) {
        if (![self canEncode] || !_state || _table.pipeline!=_state || _storage || _slm || _indirect) {
            self.cb.invalid=YES;
            return;
        }
        // Lower the bound slots to an inlined GPU switch. Never key this ISA
        // solely by the entry AIR or mutate a shared pipeline.
        XeMTLFunction *a, *b;
        @synchronized(_table) { a=_table.first; b=_table.second; }
        if (!a || !b) { self.cb.invalid=YES; return; }
        if (_state->_targets[0]!=a || _state->_targets[1]!=b) {
            _state=linkVisible(_state->_entry,a,b);
            if (!_state) { self.cb.invalid=YES; return; }
        }
    }
    const nm_intel_cs_binary_t *k = _state ? _state->_kernel : NULL;
    if (k && _state->_arguments) {
        if (![self canEncode] || _storage || _slm || _offsets[0]%8 || _buffers[0].length-_offsets[0]<24 ||
            !_resident[0] || !_resident[1] || _resident[0]==_resident[1] ||
            g.width!=64 || g.height!=1 || g.depth!=1 || t.width!=64 || t.height!=1 || t.depth!=1) {
            self.cb.invalid=YES;
            return;
        }
        self.cb.operation=^BOOL(const XeTransport *transport) {
            XeMTLBuffer *args=self->_buffers[0];
            if (args.argOffset!=self->_offsets[0] || args.argSource!=self->_resident[0] ||
                args.argDestination!=self->_resident[1]) return NO;
            uint64_t record[3];
            memcpy(record,(uint8_t *)self->_buffers[0].contents+self->_offsets[0],sizeof(record));
            XeBinding b[3]={{record,sizeof(record),0}};
            for (unsigned i=0;i<2;i++) {
                XeMTLBuffer *r=self->_resident[i];
                uint64_t off=record[i]-argumentVA(i);
                if (off%4 || off>r.length || r.length-off<16384) return NO;
                b[i+1]=(XeBinding){r.contents,r.capacity,0};
            }
            return transport->compute && transport->compute(self->_state->_kernel,b,64,0,NULL);
        };
        return;
    }
    if (k && (_state->_array || k->num_buffers==1)) {
        BOOL array=_state->_array;
        unsigned layers=_state->_layers;
        if (![self canEncode] || _slm || t.width!=32 || t.height!=1 || t.depth!=1 ||
            (layers ? (_storage.layers!=layers || g.width!=2 || g.height!=64 || g.depth!=layers) :
             array ? (_storage.arrayLength!=4 || g.width!=4 || g.height!=128 || g.depth!=4) :
             (_storage || g.width!=2048 || g.height!=1 || g.depth!=1 ||
              _buffers[0].length-_offsets[0]<262144))) { self.cb.invalid=YES; return; }
        self.cb.operation=^BOOL(const XeTransport *transport) {
            XeBinding b[3]={};
            if (array) b[0]=(XeBinding){self->_storage.linear,layers ? 131072u : 262144u,0};
            else b[0]=(XeBinding){self->_buffers[0].contents,self->_buffers[0].capacity,self->_offsets[0]};
            const void *args=self->_indirect ? (uint8_t *)self->_indirect.contents+self->_argumentOffset : NULL;
            return transport->compute && transport->compute(self->_state->_kernel,b,(unsigned)g.width,layers,args);
        };
        return;
    }
    if (k && (_state->_ci || _state->_ciBuffer)) {
        BOOL texture = _state->_ci;
        uint32_t params[3] = {};
        if (_buffers[0].length - _offsets[0] >= sizeof(params))
            memcpy(params, (uint8_t *)_buffers[0].contents + _offsets[0], sizeof(params));
        unsigned pitch = params[1];
        if (![self canEncode] || _slm || g.width!=2 || g.height!=256 || g.depth!=1 ||
            t.width!=32 || t.height!=1 || t.depth!=1 || params[0]!=256 || params[2]!=1024 ||
            (pitch!=768 && !(texture && pitch==1024)) ||
            _buffers[1].length-_offsets[1] < 256*pitch ||
            (texture ? (!_storage.iosurface || _storage.layers || _storage.arrayLength==4) :
             (_storage || _buffers[2]==_buffers[1] || _buffers[2].length-_offsets[2]<262144))) {
            self.cb.invalid=YES;
            return;
        }
        self.cb.operation=^BOOL(const XeTransport *transport) {
            XeBinding dst=texture ? (XeBinding){IOSurfaceGetBaseAddress(self->_storage.iosurface),262144,0} :
                (XeBinding){self->_buffers[2].contents,self->_buffers[2].capacity,self->_offsets[2]};
            XeBinding src={self->_buffers[1].contents,self->_buffers[1].capacity,self->_offsets[1]};
            return transport->convert && transport->convert(self->_state->_kernel,dst,src,pitch);
        };
        return;
    }
    if (_storage.layers || _storage.arrayLength==4 || ![self canEncode] || !k || !g.width || g.width > 65536 || g.depth != 1 ||
        g.height != (_storage ? 256 : 1) || t.width != k->local_size[0] || t.height != 1 || t.depth != 1 ||
        !!_storage != (!k->num_buffers) || (_storage && g.width != 8) ||
        (_slm && (!k->shared_bytes || k->shared_bytes + _slm > 1024))) {
        self.cb.invalid = YES;
        return;
    }
    if (_state->_lu) {
        // Fixed 25G342 column ABI. Snapshot metadata in the command BO so a
        // client cannot change the byte stride after validation.
        if (g.width!=64 || _offsets[0] || _offsets[1] || _offsets[2] ||
            _buffers[0].length<16384 || _buffers[1].length<16384 || _buffers[2].length<12 ||
            _buffers[0]==_buffers[1] || _buffers[0]==_buffers[2] || _buffers[1]==_buffers[2]) {
            self.cb.invalid=YES; return;
        }
        self.cb.operation=^BOOL(const XeTransport *transport) {
            XeBinding b[3]={};
            for (unsigned i=0;i<3;i++)
                b[i]=(XeBinding){self->_buffers[i].contents,self->_buffers[i].capacity,0};
            return transport->column && transport->column(self->_state->_kernel,b);
        };
        return;
    }
    if (_state->_mps && g.width > 1024) { self.cb.invalid = YES; return; }
    if (!_storage)
        for (unsigned i = 0; i < 3; i++) {
            if ((k->shared_bytes || _state->_atomic) && i == 1) continue;
            NSUInteger required = g.width * 256;
            if (i == 2) {
                if (_state->_mps) required = 2;
                else if (_state->_atomic) required = 18 * 4;
                else if (k->shared_bytes) required = g.width * 4;
            }
            if (_buffers[i].length - _offsets[i] < required) {
                self.cb.invalid = YES;
                return;
            }
        }
    self.cb.operation = ^BOOL(const XeTransport *transport) {
        XeBinding bindings[3] = {};
        if (self->_storage) {
            bindings[0] = (XeBinding){IOSurfaceGetBaseAddress(self->_storage.iosurface), 262144, 0};
        } else
            for (unsigned i = 0, j = 0; i < 3; i++) {
                if ((k->shared_bytes || self->_state->_atomic) && i == 1) continue;
                bindings[j++] =
                    (XeBinding){self->_buffers[i].contents, self->_buffers[i].capacity, self->_offsets[i]};
            }
        // A dispatch owns its allocation size. Do not mutate the cached PSO.
        nm_intel_cs_binary_t dispatch = *self->_state->_kernel;
        dispatch.shared_bytes += (uint32_t)self->_slm;
        return transport->compute && transport->compute(&dispatch, bindings, (unsigned)g.width,0,NULL);
    };
}
@end

#include "Blit.inc"
#include "Render.inc"

@implementation XeMTLCommandBuffer
- (id<MTLBlitCommandEncoder>)blitCommandEncoder {
    if (![self begin]) return nil;
    XeMTLBlitCommandEncoder *e = [XeMTLBlitCommandEncoder new];
    e.cb = self;
    return (id)e;
}
- (id<MTLParallelRenderCommandEncoder>)parallelRenderCommandEncoderWithDescriptor:
    (MTLRenderPassDescriptor *)d {
    return nil;
}
- (id<MTLResourceStateCommandEncoder>)resourceStateCommandEncoder {
    return nil;
}
- (BOOL)begin {
    @synchronized(self) {
        if (_result || _cancelled || _queue.revoked) return NO;
        if (_active || _operation || _invalid) {
            _invalid=YES;
            return NO;
        }
        _active=YES;
        return YES;
    }
}
- (id<MTLComputeCommandEncoder>)computeCommandEncoder {
    if (![self begin]) return nil;
    XeMTLComputeCommandEncoder *e = [XeMTLComputeCommandEncoder new];
    e.cb = self;
    return (id)e;
}
- (id<MTLRenderCommandEncoder>)renderCommandEncoderWithDescriptor:(MTLRenderPassDescriptor *)d {
    MTLRenderPassColorAttachmentDescriptor *a = d.colorAttachments[0];
    MTLRenderPassStencilAttachmentDescriptor *s = d.stencilAttachment;
    BOOL ms = [a.texture isMemberOfClass:XeMTLTexture.class] && a.texture.sampleCount == 4;
    BOOL validStore = ms ?
        a.loadAction == MTLLoadActionClear && !a.clearColor.red && !a.clearColor.green &&
        !a.clearColor.blue && a.clearColor.alpha == 1 && !s.texture && !d.colorAttachments[1].texture &&
        a.storeAction == MTLStoreActionMultisampleResolve && !a.resolveSlice && !a.resolveLevel &&
        !a.resolveDepthPlane && [a.resolveTexture isMemberOfClass:XeMTLTexture.class] &&
        a.resolveTexture.iosurface && a.resolveTexture.pixelFormat == a.texture.pixelFormat &&
        a.resolveTexture.usage == MTLTextureUsageRenderTarget :
        a.loadAction == MTLLoadActionLoad && a.storeAction == MTLStoreActionStore && !a.resolveTexture;
    if (![a.texture isMemberOfClass:XeMTLTexture.class] || !(a.texture.usage & MTLTextureUsageRenderTarget) ||
        !validStore || (!ms && !a.texture.iosurface && !((XeMTLTexture *)a.texture).linear) || a.level || a.slice ||
        a.depthPlane || (s.texture && (![s.texture isMemberOfClass:XeMTLTexture.class] ||
        s.texture.pixelFormat != MTLPixelFormatStencil8 || s.loadAction != MTLLoadActionClear || s.clearStencil ||
        s.storeAction != MTLStoreActionStore || s.level || s.slice || s.depthPlane || d.depthAttachment.texture ||
        a.texture.pixelFormat != MTLPixelFormatBGRA8Unorm))) {
        _invalid = YES;
        return nil;
    }
    MTLRenderPassColorAttachmentDescriptor *b = d.colorAttachments[1];
    MTLRenderPassDepthAttachmentDescriptor *z = d.depthAttachment;
    if (z.texture && (![z.texture isMemberOfClass:XeMTLTexture.class] ||
        z.texture.pixelFormat!=MTLPixelFormatDepth32Float || z.texture.usage!=MTLTextureUsageRenderTarget ||
        z.loadAction!=MTLLoadActionClear || z.clearDepth!=1 || z.storeAction!=MTLStoreActionStore ||
        z.level || z.slice || z.depthPlane || z.resolveTexture || ms)) {
        _invalid=YES; return nil;
    }
    for (unsigned i=1;i<8;i++) {
        MTLRenderPassColorAttachmentDescriptor *c=d.colorAttachments[i];
        if (!c.texture) continue;
        if (i>=4 || !d.colorAttachments[i-1].texture || ms || s.texture ||
            ![c.texture isMemberOfClass:XeMTLTexture.class] || !c.texture.iosurface ||
            a.texture.pixelFormat!=MTLPixelFormatBGRA8Unorm ||
            (c.texture.pixelFormat!=MTLPixelFormatBGRA8Unorm && c.texture.pixelFormat!=MTLPixelFormatRGB10A2Unorm) ||
            c.texture.usage!=MTLTextureUsageRenderTarget || c.loadAction!=MTLLoadActionLoad ||
            c.storeAction!=MTLStoreActionStore || c.resolveTexture || c.level || c.slice || c.depthPlane) {
            _invalid=YES; return nil;
        }
        for (unsigned j=0;j<i;j++) if (d.colorAttachments[j].texture.iosurface==c.texture.iosurface) {
            _invalid=YES; return nil;
        }
    }
    if (![self begin]) return nil;
    XeMTLRenderCommandEncoder *e = [XeMTLRenderCommandEncoder new];
    e.cb = self;
    e.stencil = (XeMTLTexture *)s.texture;
    e.third=(id)d.colorAttachments[2].texture;
    e.fourth=(id)d.colorAttachments[3].texture;
    e.second = (XeMTLTexture *)b.texture;
    e.depth = (XeMTLTexture *)z.texture;
    e.multisample = ms;
    e.target = (XeMTLTexture *)(ms ? a.resolveTexture : a.texture);
    return (id)e;
}
- (void)addCompletedHandler:(MTLCommandBufferHandler)handler {
    @synchronized(self) {
        if (!_result && handler) [_handlers addObject:[handler copy]];
    }
}
- (void)encodeWaitForEvent:(id<MTLEvent>)event value:(uint64_t)value {
    if (_active || _result || _dependency || _operation || ![event isMemberOfClass:XeSharedEvent.class]) {
        _invalid = YES;
        return;
    }
    _dependency = (XeSharedEvent *)event;
    _threshold = value;
}
- (void)encodeSignalEvent:(id<MTLEvent>)event value:(uint64_t)value {
    if (_active || _result || _event || !_operation || ![event isMemberOfClass:XeSharedEvent.class]) {
        _invalid = YES;
        return;
    }
    _event = (XeSharedEvent *)event;
    _signal = value;
}
// Internal queue-owner hooks. Metal has no public cancellation selector
// or cancellation code. Never interrupt a scheduled DMA operation.
- (void)xeCancel {
    @synchronized(self) {
        if (_result<=MTLCommandBufferStatusCommitted) _cancelled=YES;
    }
}
- (void)failCommand:(MTLCommandBufferError)code reason:(NSString *)reason {
    _failure=[NSError errorWithDomain:MTLCommandBufferErrorDomain code:code
                             userInfo:@{NSLocalizedDescriptionKey:reason}];
    _result=MTLCommandBufferStatusError;
}
- (void)commit {
    @synchronized(self) {
        // Offline objects do not pass through Apple's debug queue proxy.
        // Diagnose API ordering separately from expected transport errors.
        if ((_active || _result) && getenv("XE_CHECK_COMMAND_ORDER"))
            NSLog(@"XeMTL: commit with %@, status=%lu", _active ? @"open encoder" : @"prior submission",
                  (unsigned long)_result);
        if (_result) return;
        BOOL (^operation)(const XeTransport *) = _operation;
        _operation = nil;
        BOOL valid = !_producer && _queue.owner.transport && !_active && !_invalid && operation;
        _producer=nil;
        _fence=nil;
        if (_queue.revoked) [self failCommand:MTLCommandBufferErrorAccessRevoked reason:@"Queue isolated"];
        else if (_cancelled) [self failCommand:MTLCommandBufferErrorNotPermitted reason:@"Submission cancelled"];
        else if (!valid) [self failCommand:MTLCommandBufferErrorInvalidResource reason:@"Invalid command encoding"];
        else _result=MTLCommandBufferStatusCommitted;
        if (_traceID)
            os_signpost_interval_begin(commandLog, _traceID, "CommandBuffer", "cb=%{public}llu", _traceID);
        dispatch_group_async(_completion, _queue.worker, ^{
            BOOL ok = !self.failure && (!self.dependency ||
                [self.dependency waitUntilSignaledValue:self.threshold timeoutMS:5000]);
            XeTimes times={0};
            @synchronized(self) {
                if (!self.failure) {
                    if (self.queue.revoked) [self failCommand:MTLCommandBufferErrorAccessRevoked reason:@"Queue isolated"];
                    else if (self.cancelled) [self failCommand:MTLCommandBufferErrorNotPermitted reason:@"Submission cancelled"];
                    else if (!ok) [self failCommand:MTLCommandBufferErrorTimeout reason:@"Shared event timeout"];
                    else self.result=MTLCommandBufferStatusScheduled;
                }
                ok=!self.failure;
                self.dependency=nil;
            }
            if (ok) {
                xeMeasure(&times);
                ok=operation(self.queue.owner.transport);
                xeMeasure(NULL);
            }
            @synchronized(self) {
                if (ok) self.timing=times;
                if (ok) self.result=MTLCommandBufferStatusCompleted;
                else if (!self.failure) [self failCommand:MTLCommandBufferErrorInternal reason:@"Transport failed"];
                if (ok) self.event.signaledValue = self.signal;
            }
            if (self->_traceID)
                os_signpost_interval_end(commandLog, self->_traceID, "CommandBuffer",
                                         "cb=%{public}llu ok=%{public}d", self->_traceID, ok);
            for (MTLCommandBufferHandler handler in self.handlers)
                handler((id)self);
            [self.handlers removeAllObjects];
        });
    }
}
- (CFTimeInterval)kernelStartTime { return self.timing.kernelStart; }
- (CFTimeInterval)kernelEndTime { return self.timing.kernelEnd; }
- (CFTimeInterval)GPUStartTime { return self.timing.gpuStart; }
- (CFTimeInterval)GPUEndTime { return self.timing.gpuEnd; }
- (void)waitUntilCompleted {
    // Pair with commit's lock so a waiter cannot observe the status before
    // dispatch_group_async has enrolled the completion handlers.
    @synchronized(self) {
        if (_result == MTLCommandBufferStatusNotEnqueued) {
            if (getenv("XE_CHECK_COMMAND_ORDER")) NSLog(@"XeMTL: wait before submission");
            return;
        }
    }
    dispatch_group_wait(_completion, DISPATCH_TIME_FOREVER);
}
- (MTLCommandBufferStatus)status {
    @synchronized(self) {
        return _result;
    }
}
- (NSError *)error {
    @synchronized(self) { return _failure; }
}
@end

#include "Suballocate.inc"
@implementation XePrototypeDevice
#include "Fence.inc"
#include "ArchiveDevice.inc"
#include "Async.inc"
#include "Memory.inc"
- (BOOL)supportsTextureSampleCount:(NSUInteger)count {
    return count == 1 || count == 4;
}
- (id<MTLSharedEvent>)newSharedEvent {
    return (id)[XeSharedEvent new];
}
- (id<MTLDepthStencilState>)newDepthStencilStateWithDescriptor:(MTLDepthStencilDescriptor *)d {
    if (d.depthCompareFunction == MTLCompareFunctionAlways && !d.depthWriteEnabled) {
        XeMTLDepthStencilState *state = [XeMTLDepthStencilState new];
        state.stencil = YES;
        state.replace = d.frontFaceStencil.stencilCompareFunction == MTLCompareFunctionAlways;
        for (unsigned i=0; i<2; i++) {
            MTLStencilDescriptor *f = i ? d.backFaceStencil : d.frontFaceStencil;
            if (!f || (f.readMask & 255) != 255 || (f.writeMask & 255) != (state.replace ? 255u : 0u) ||
                f.stencilCompareFunction != (state.replace ? MTLCompareFunctionAlways : MTLCompareFunctionEqual) ||
                f.depthStencilPassOperation != (state.replace ? MTLStencilOperationReplace : MTLStencilOperationKeep) ||
                f.stencilFailureOperation != MTLStencilOperationKeep || f.depthFailureOperation != MTLStencilOperationKeep)
                return nil;
        }
        return (id)state;
    }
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
static BOOL addressMode(MTLSamplerAddressMode m,enum nm_address *out) {
    switch (m) {
    case MTLSamplerAddressModeClampToEdge: *out=NM_CLAMP; break;
    case MTLSamplerAddressModeRepeat: *out=NM_REPEAT; break;
    case MTLSamplerAddressModeMirrorRepeat: *out=NM_MIRROR_REPEAT; break;
    case MTLSamplerAddressModeClampToBorderColor: *out=NM_BORDER; break;
    default: return NO;
    }
    return YES;
}
- (id<MTLSamplerState>)newSamplerStateWithDescriptor:(MTLSamplerDescriptor *)d {
    return xeMakeSampler(d);
}
static id<MTLSamplerState> xeMakeSampler(MTLSamplerDescriptor *d) {
    nm_sampler desc={0};
    BOOL linear=d.minFilter==MTLSamplerMinMagFilterLinear;
    BOOL mip=d.mipFilter==MTLSamplerMipFilterLinear;
    if (!d || !d.normalizedCoordinates || d.lodMinClamp!=0 || d.maxAnisotropy!=1 ||
        d.minFilter!=d.magFilter || d.minFilter>MTLSamplerMinMagFilterLinear ||
        (mip ? (!linear || !(d.lodMaxClamp>=1)) : d.mipFilter!=MTLSamplerMipFilterNotMipmapped) ||
        d.compareFunction>MTLCompareFunctionAlways ||
        !addressMode(d.sAddressMode,&desc.x) || !addressMode(d.tAddressMode,&desc.y) ||
        !addressMode(d.rAddressMode,&desc.z)) return nil;
    desc.compare=(unsigned)d.compareFunction;
    switch (d.borderColor) {
    case MTLSamplerBorderColorOpaqueWhite: desc.border[0]=desc.border[1]=desc.border[2]=desc.border[3]=1; break;
    case MTLSamplerBorderColorOpaqueBlack: desc.border[3]=1; break;
    case MTLSamplerBorderColorTransparentBlack: break;
    default: return nil;
    }
    BOOL extended=desc.x || desc.y || desc.z || desc.compare;
    if (mip && extended) return nil;
    XeMTLSamplerState *s=[XeMTLSamplerState new];
    s.descriptor=desc;
    s.label=d.label;
    s.linear=linear;
    s.linearMip=mip;
    s.reflectedOnly=extended || (linear && !mip);
    return (id)s;
}
- (id<MTLTexture>)newTextureWithDescriptor:(MTLTextureDescriptor *)d {
    NSUInteger n=textureLayout(d).size;
    if (n) {
        XeMTLTexture *t=[XeMTLTexture new];
        t.linear=[t allocatePages:n];
        if (!t.linear) return nil;
        t.side=d.width; t.layers=d.textureType==MTLTextureTypeCube ? 6 : d.depth==8 ? 8 : 0;
        t.usage=d.usage;
        t.format=d.pixelFormat;
        [self charge:t size:n];
        return (id)t;
    }
    if (d.textureType == MTLTextureType2DMultisample && d.sampleCount == 4 &&
        d.width == 256 && d.height == 256 && d.depth == 1 && d.arrayLength == 1 &&
        d.mipmapLevelCount == 1 && d.pixelFormat == MTLPixelFormatBGRA8Unorm &&
        d.storageMode == MTLStorageModePrivate && d.usage == MTLTextureUsageRenderTarget) {
        XeMTLTexture *t = [XeMTLTexture new];
        t.multisample = YES; // transient allocation belongs to the render submission
        t.format = d.pixelFormat;
        t.usage = d.usage;
        [self charge:t size:t.z.length];
        return (id)t;
    }
    if ((d.pixelFormat == MTLPixelFormatDepth32Float || d.pixelFormat == MTLPixelFormatStencil8) && d.textureType == MTLTextureType2D && d.width == 256 &&
        d.height == 256 && d.depth == 1 && d.mipmapLevelCount == 1 && d.sampleCount == 1 &&
        d.arrayLength == 1 && d.usage == MTLTextureUsageRenderTarget &&
        d.storageMode == MTLStorageModePrivate) {
        XeMTLTexture *t = [XeMTLTexture new];
        t.z = [NSMutableData dataWithLength:d.pixelFormat == MTLPixelFormatStencil8 ? 65536 : 262144];
        t.format = d.pixelFormat;
        t.usage = d.usage;
        [self charge:t size:t.z.length];
        return (id)t;
    }
    BOOL hdr = d.pixelFormat == MTLPixelFormatRGBA16Float;
    if (d.textureType != MTLTextureType2D || d.width != d.height || d.depth != 1 ||
        (hdr ? (d.width != 64 && d.width != 256) : ((d.pixelFormat != MTLPixelFormatRGBA8Unorm && d.pixelFormat != MTLPixelFormatDepth32Float) || (d.width != 128 && d.width != 256))) ||
        d.usage != MTLTextureUsageShaderRead ||
        d.storageMode != MTLStorageModeShared || d.mipmapLevelCount != (hdr && d.width == 64 ? 2 : 1) || d.sampleCount != 1 ||
        d.arrayLength != 1)
        return nil;
    XeMTLTexture *t = [XeMTLTexture new];
    t.format = d.pixelFormat;
    t.usage = d.usage;
    t.side = d.width;
    t.rgba = [NSMutableData dataWithLength:hdr ? (d.width == 64 ? 40960 : 524288) : d.width * d.height * 4];
    [self charge:t size:t.rgba.length];
    return (id)t;
}
- (id<MTLCommandQueue>)newCommandQueue {
    XeMTLCommandQueue *q = [XeMTLCommandQueue new];
    q.owner = self;
    q.worker = dispatch_queue_create("org.hacktion.XeMTL.queue", DISPATCH_QUEUE_SERIAL);
    return (id)q;
}
- (id<MTLBuffer>)newBufferWithBytesNoCopy:(void *)bytes length:(NSUInteger)n options:(MTLResourceOptions)options
                              deallocator:(void (^)(void *, NSUInteger))release {
    if (!bytes || ((uintptr_t)bytes & 4095) || !n || n%4096 || n>(1u<<24) || options) return nil;
    XeMTLBuffer *b = [XeMTLBuffer new];
    b.pages = bytes;
    b.requested = b.capacity = n;
    b.releasePages = release ?: ^(void *p, NSUInteger size) { (void)p; (void)size; };
    return (id)b;
}
- (id<MTLBuffer>)newBufferWithLength:(NSUInteger)n options:(MTLResourceOptions)opts {
    if (!n || n > (1u << 24) || opts != MTLResourceStorageModeShared) return nil;
    size_t size = (n + 4095) & ~4095ull;
    XeMTLBuffer *b = [XeMTLBuffer new];
    b.pages = [b allocatePages:size];
    if (!b.pages) return nil;
    b.capacity = size;
    b.requested = n;
    [self charge:b size:size];
    return (id)b;
}
- (id<MTLTexture>)newTextureWithDescriptor:(MTLTextureDescriptor *)d
                                 iosurface:(IOSurfaceRef)s
                                     plane:(NSUInteger)plane {
    if (s && IOSurfaceGetPlaneCount(s)==2) {
        BOOL ten=IOSurfaceGetPixelFormat(s)=='x420';
        if ((!ten && IOSurfaceGetPixelFormat(s)!='420v') || plane>1 ||
            IOSurfaceGetWidth(s)!=256 || IOSurfaceGetHeight(s)!=256 ||
            d.textureType!=MTLTextureType2D || d.arrayLength!=1 || d.depth!=1 ||
            d.mipmapLevelCount!=1 || d.sampleCount!=1 || d.storageMode!=MTLStorageModeShared ||
            d.usage!=MTLTextureUsageShaderRead) return nil;
        MTLPixelFormat expected=ten ? (plane ? MTLPixelFormatRG16Unorm : MTLPixelFormatR16Unorm)
                                    : (plane ? MTLPixelFormatRG8Unorm : MTLPixelFormatR8Unorm);
        size_t side=256u>>plane, bpp=(ten ? 2u : 1u)<<plane;
        size_t pitch=IOSurfaceGetBytesPerRowOfPlane(s,plane), size=IOSurfaceGetAllocSize(s);
        uintptr_t base=(uintptr_t)IOSurfaceGetBaseAddress(s);
        XeSurfaceLayout layout={ten ? XeP010:XeNV12,2,0,256,256,size,{}};
        for (unsigned i=0;i<2;++i)
            layout.plane[i]=(XePlaneLayout){IOSurfaceGetWidthOfPlane(s,i),IOSurfaceGetHeightOfPlane(s,i),
                IOSurfaceGetBytesPerElementOfPlane(s,i),IOSurfaceGetBytesPerRowOfPlane(s,i),
                (uintptr_t)IOSurfaceGetBaseAddressOfPlane(s,i)-base};
        if (!xeValidSurface(&layout)) return nil;
        size_t off=layout.plane[plane].offset;
        if (!base || base%4096 || !size || size%4096 || size>(1u<<24) || off>=size || off%64 ||
            pitch<side*bpp || pitch%64 || pitch>(size-off)/side || pitch>262144 ||
            d.width!=side || d.height!=side || d.pixelFormat!=expected ||
            IOSurfaceGetWidthOfPlane(s,plane)!=side || IOSurfaceGetHeightOfPlane(s,plane)!=side ||
            IOSurfaceGetBytesPerElementOfPlane(s,plane)!=bpp) return nil;
        XeMTLTexture *t=[XeMTLTexture new];
        t.backing=(__bridge id)s;
        t.side=side; t.format=expected; t.usage=d.usage;
        t.video=ten ? 2 : 1; t.plane=plane; t.pitch=pitch; t.planeOffset=off;
        return (id)t;
    }
    BOOL hdr = d.pixelFormat == MTLPixelFormatRGBA16Float;
    unsigned bpp = hdr ? 8 : 4;
    BOOL opaque = s && !IOSurfaceGetPixelFormat(s) && d.pixelFormat == MTLPixelFormatBGRA8Unorm &&
                  d.usage == MTLTextureUsageUnknown;
    BOOL tile = opaque || d.pixelFormat == MTLPixelFormatRGB10A2Unorm;
    if (!s || plane || (hdr && d.usage != MTLTextureUsageRenderTarget) || IOSurfaceGetPlaneCount(s) || IOSurfaceGetWidth(s) != 256 ||
        IOSurfaceGetHeight(s) != 256 || IOSurfaceGetBytesPerRow(s) != 256*bpp ||
        IOSurfaceGetBytesPerElement(s) != bpp || IOSurfaceGetAllocSize(s) < 65536*bpp ||
        IOSurfaceGetPixelFormat(s) != (hdr ? 'RGhA' : tile ? 0 : 0x42475241) ||
        (!tile && !hdr && d.pixelFormat != MTLPixelFormatBGRA8Unorm) || d.width != 256 || d.height != 256 ||
        d.textureType != MTLTextureType2D || d.arrayLength != 1 || d.depth != 1 || d.mipmapLevelCount != 1 ||
        d.sampleCount != 1 ||
        (!opaque && d.usage != MTLTextureUsageRenderTarget && d.usage != MTLTextureUsageShaderWrite &&
         (tile || d.usage!=(MTLTextureUsageRenderTarget|MTLTextureUsageShaderRead))) ||
        d.storageMode != MTLStorageModeShared)
        return nil;
    if (!hdr) {
        XeSurfaceLayout layout={opaque || !tile ? XeBGRA8:XeRGB10A2,1,tile,256,256,
            IOSurfaceGetAllocSize(s),{{256,256,4,IOSurfaceGetBytesPerRow(s),0}}};
        if (!xeValidSurface(&layout)) return nil;
    }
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
    return [XeMTLDevice render:desc device:self strict:NO error:error];
}
@end
