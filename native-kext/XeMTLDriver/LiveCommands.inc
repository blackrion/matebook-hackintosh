// SPDX-License-Identifier: MIT
@interface MTLIOAccelCommandQueue (XeCreate)
- (instancetype)initWithDevice:(id)d descriptor:(MTLCommandQueueDescriptor *)desc;
@end
@interface MTLIOAccelCommandBuffer (XeCreate)
- (instancetype)initWithQueue:(id)q retainedReferences:(BOOL)retain;
// 25G342 exposes the option setter on _MTLCommandBuffer after initialization.
- (void)setErrorOptions:(MTLCommandBufferErrorOption)options;
- (void)getCurrentKernelCommandBufferPointer:(void **)p end:(void **)end;
- (void)growKernelCommandBuffer:(NSUInteger)n;
- (void)setCurrentKernelCommandBufferPointer:(void *)p;
- (void)beginSegment:(void *)p;
- (void *)ioAccelResourceList;
- (void)endCurrentSegment;
@end
@interface _MTLCommandEncoder : _MTLObjectWithLabel <MTLCommandEncoder, MTLCommandEncoderSPI> @end
@interface MTLIOAccelCommandEncoder : _MTLCommandEncoder <MTLCommandEncoder, MTLCommandEncoderSPI>
- (instancetype)initWithCommandBuffer:(id)cb;
@end
@interface MTLIOAccelRenderCommandEncoder : MTLIOAccelCommandEncoder <MTLRenderCommandEncoder, MTLRenderCommandEncoderSPI>
- (instancetype)initWithCommandBuffer:(id)cb descriptor:(MTLRenderPassDescriptor *)d;
@end
@interface MTLIOAccelComputeCommandEncoder : MTLIOAccelCommandEncoder <MTLComputeCommandEncoder, MTLComputeCommandEncoderSPI> @end
@interface MTLIOAccelBlitCommandEncoder : MTLIOAccelCommandEncoder <MTLBlitCommandEncoder> @end

// The PSO owns the primary immutable shader. Only an unseen local size needs
// another compile. All dispatches relocate into their own arena.
typedef struct XeLocalVariant {
    nm_pipeline pipeline;
    struct XeLocalVariant *next;
} XeLocalVariant;
static BOOL xeSameShape(const nm_pipeline *p, MTLSize shape) {
    return p->cs.local_size[0]==shape.width && p->cs.local_size[1]==shape.height &&
           p->cs.local_size[2]==shape.depth;
}
@interface XeLiveProgram : NSObject {
    XeLocalVariant *_variants[XeMaxThreadsPerGroup+1];
@public
    nm_vertex_layout attributes[16];
    nm_blend blend[XeColorTargets];
    MTLPixelFormat formats[XeColorTargets];
}
@property(nonatomic,strong) XeMTLFunction *first,*fragment;
@property(nonatomic,strong) id<MTLDevice> device;
@property(atomic) NSUInteger compilationCount;
@property(nonatomic) BOOL depth,stencil;
@end
@implementation XeLiveProgram
- (nm_status)link:(nm_pipeline *)pipeline threads:(MTLSize)shape partial:(BOOL)partial {
    self.compilationCount++;
    nm_air_module_t entry=_first->_air;
    entry.guard_grid=partial;
    entry.workgroup_height=(uint16_t)shape.height;
    entry.workgroup_depth=(uint16_t)shape.depth;
    unsigned total=(unsigned)(shape.width*shape.height*shape.depth);
    return nm_link_relocatable(pipeline,&entry,_fragment ? &_fragment->_air:NULL,attributes,_depth,_stencil,total);
}
- (const nm_pipeline *)variantForThreads:(MTLSize)shape primary:(const nm_pipeline *)primary partial:(BOOL)partial {
    if (!shape.width || !shape.height || !shape.depth || shape.width>XeMaxThreadsPerGroup ||
        shape.height>XeMaxThreadsPerGroup || shape.depth>XeMaxThreadsPerGroup) return NULL;
    NSUInteger total=shape.width*shape.height*shape.depth;
    if (total>XeMaxThreadsPerGroup || total>primary->reflection.max_threads) return NULL;
    if (partial && (primary->cs.uses_barrier || primary->cs.shared_bytes)) return NULL;
    if (!partial && xeSameShape(primary,shape)) return primary;
    // A 64x1 group and an 8x8 group require different local ID generation.
    @synchronized (self) {
        for (XeLocalVariant *v=_variants[total];v;v=v->next)
            if (v->pipeline.guard_grid==partial && xeSameShape(&v->pipeline,shape)) return &v->pipeline;
        XeLocalVariant *v=calloc(1,sizeof(*v));
        if (!v) return NULL;
        if ([self link:&v->pipeline threads:shape partial:partial]!=NM_OK || !xeSameShape(&v->pipeline,shape)) {
            nm_pipeline_free(&v->pipeline); free(v); return NULL;
        }
        v->next=_variants[total];
        _variants[total]=v;
        return &v->pipeline;
    }
}
- (void)dealloc {
    for (unsigned i=1;i<=XeMaxThreadsPerGroup;i++) while (_variants[i]) {
        XeLocalVariant *v=_variants[i];
        _variants[i]=v->next;
        nm_pipeline_free(&v->pipeline); free(v);
    }
}
@end
static char xeProgramKey;
static id xeLivePipeline(id<MTLDevice> dev,id fn,MTLRenderPipelineDescriptor *d,NSError **error) {
    XeLiveProgram *program=[XeLiveProgram new];
    program.device=dev;
    program.first=d ? (id)d.vertexFunction:fn;
    program.fragment=(id)d.fragmentFunction;
    if (![program.first isKindOfClass:XeMTLFunction.class] || (d && ![program.fragment isKindOfClass:XeMTLFunction.class]))
        return fail(error,MTLLibraryErrorDomain,MTLLibraryErrorCompileFailure,@"Missing AIR entry");
    if (d) {
        program.depth=d.depthAttachmentPixelFormat==MTLPixelFormatDepth32Float;
        program.stencil=d.stencilAttachmentPixelFormat==MTLPixelFormatStencil8;
        unsigned count=program.fragment->_air.color_count;
        if (d.rasterSampleCount!=XeSampleCount || !count || count>XeColorTargets || !xeVertexLayout(d,program->attributes) ||
            (d.depthAttachmentPixelFormat && !program.depth) || (d.stencilAttachmentPixelFormat && !program.stencil)) return nil;
        for (unsigned i=0;i<count;i++) {
            MTLRenderPipelineColorAttachmentDescriptor *a=d.colorAttachments[i];
            nm_format fmt;
            if (!xePixel(a.pixelFormat,&fmt) || a.writeMask!=MTLColorWriteMaskAll || !reflectedBlend(a,program->blend+i)) return nil;
            program->formats[i]=a.pixelFormat;
        }
    }
    unsigned limit=program.first->_air.max_work_group_size;
    unsigned local=limit && limit<XeMaxThreadsPerGroup ? limit : XeMaxThreadsPerGroup;
    nm_pipeline *linked=calloc(1,sizeof(*linked));
    if (!linked || [program link:linked threads:MTLSizeMake(local,1,1) partial:NO]!=NM_OK) {
        if (linked) { nm_pipeline_free(linked); free(linked); }
        return fail(error,MTLLibraryErrorDomain,MTLLibraryErrorCompileFailure,@"Xe-LPG AIR link failed");
    }
    id state;
    if (d) {
        XeMTLRenderPipelineState *p=[XeMTLRenderPipelineState new];
        p->_generic=linked;
        state=p;
    } else {
        XeMTLComputePipelineState *p=[XeMTLComputePipelineState new];
        p->_generic=linked;
        p->_width=linked->cs.simd_size;
        state=p;
    }
    objc_setAssociatedObject(state,&xeProgramKey,program,OBJC_ASSOCIATION_RETAIN_NONATOMIC);
    return xeOwned(state,dev);
}

@interface XeMTLNativeCommandBuffer : MTLIOAccelCommandBuffer <MTLCommandBuffer, MTLCommandBufferSPI>
- (XeMTLNativeBuffer *)dependencyForEngine:(unsigned)engine;
- (void)keepDriverBuffer:(id<MTLBuffer>)buffer;
- (void)submitArena:(XeMTLNativeBuffer *)arena exec:(XeBatchExec)cmd reads:(NSArray *)reads writes:(NSArray *)writes;
@end
@interface XeMTLNativeCommandQueue : MTLIOAccelCommandQueue <MTLCommandQueue, MTLCommandQueueSPI> @end
@implementation XeMTLNativeCommandQueue
- (id<MTLCommandBuffer>)commandBuffer { return [[XeMTLNativeCommandBuffer alloc] initWithQueue:self retainedReferences:YES]; }
- (id<MTLCommandBuffer>)commandBufferWithUnretainedReferences { return [[XeMTLNativeCommandBuffer alloc] initWithQueue:self retainedReferences:NO]; }
- (id<MTLCommandBuffer>)commandBufferWithDescriptor:(MTLCommandBufferDescriptor *)d {
    if (!d) return nil;
    XeMTLNativeCommandBuffer *cb=[[XeMTLNativeCommandBuffer alloc] initWithQueue:self retainedReferences:d.retainedReferences];
    [cb setErrorOptions:d.errorOptions];
    return cb;
}
@end

// Each encoder holds only its current bindings. Keep stable slot order in the
// Family2 list and reject vanished weak bindings before encoding a stale VA.
@interface XeLiveSlots : NSObject
- (instancetype)initWithRetainedReferences:(BOOL)retain;
- (void)bind:(id)resource at:(NSUInteger)slot;
- (void)addObject:(id)resource;
- (void)removeAllObjects;
- (NSArray *)snapshot;
@end
@implementation XeLiveSlots {
    NSPointerArray *_slots;
    NSMutableIndexSet *_occupied;
    NSArray *_snapshot;
    BOOL _retained;
}
- (instancetype)initWithRetainedReferences:(BOOL)retain {
    if ((self=[super init])) {
        _retained=retain;
        _slots=retain ? [NSPointerArray strongObjectsPointerArray]:[NSPointerArray weakObjectsPointerArray];
        _occupied=[NSMutableIndexSet indexSet];
    }
    return self;
}
- (void)bind:(id)resource at:(NSUInteger)slot {
    // Keep the pointer array dense even when only high shader slots are bound.
    BOOL bound=[_occupied containsIndex:slot];
    if (!bound && !resource) return;
    NSUInteger index=[_occupied countOfIndexesInRange:NSMakeRange(0,slot)];
    void *pointer=(__bridge void *)resource;
    if (!resource) {
        [_slots removePointerAtIndex:index];
        [_occupied removeIndex:slot];
    } else if (!bound) {
        [_slots insertPointer:pointer atIndex:index];
        [_occupied addIndex:slot];
    } else {
        if ([_slots pointerAtIndex:index]==pointer) return;
        [_slots replacePointerAtIndex:index withPointer:pointer];
    }
    _snapshot=nil;
}
- (void)addObject:(id)resource { [self bind:resource at:_occupied.count ? _occupied.lastIndex+1 : 0]; }
- (void)removeAllObjects { _snapshot=nil; _slots.count=0; [_occupied removeAllIndexes]; }
- (NSArray *)snapshot {
    if (_snapshot) return _snapshot;
    if (!_occupied.count) return @[];
    NSArray *objects=_slots.allObjects;
    xeRequire(objects.count==_occupied.count);
    // Caching an unretained binding would extend the application's resource lifetime.
    if (_retained) _snapshot=objects;
    return objects;
}
@end

enum { XeAttachmentSlots=6, XeStageBuffers=31, XeIndexSlot=2*XeTextureSlots };
@interface XeLivePass : NSObject {
    NSPointerArray *_stageBuffers[3];
@public
    nm_bindings bindings;
}
@property(nonatomic,weak) XeMTLNativeCommandBuffer *cb;
@property(nonatomic,strong) XeLiveSlots *reads,*writes;
@property(nonatomic,readonly) NSArray *currentReads,*currentWrites;
@property(nonatomic,strong) id pipeline;
@property(nonatomic,strong) XeLiveProgram *program;
@end
@implementation XeLivePass
- (void)setCb:(XeMTLNativeCommandBuffer *)cb {
    _cb=cb;
    BOOL ret=cb.retainedReferences;
    _reads=[[XeLiveSlots alloc] initWithRetainedReferences:ret];
    _writes=[[XeLiveSlots alloc] initWithRetainedReferences:ret];
    for (unsigned s=0;s<3;s++) {
        _stageBuffers[s]=ret ? [NSPointerArray strongObjectsPointerArray]:[NSPointerArray weakObjectsPointerArray];
        _stageBuffers[s].count=XeStageBuffers;
    }
}
- (NSArray *)currentReads { return [_reads snapshot]; }
- (NSArray *)currentWrites { return [_writes snapshot]; }
- (void)setPipeline:(id)p {
    _program=objc_getAssociatedObject(p,&xeProgramKey);
    xeRequire(_program && _program.device==_cb.device);
    _pipeline=p;
}
- (void)submit:(XeMTLNativeBuffer *)arena bytes:(size_t)n engine:(unsigned)engine {
    XeMTLNativeBuffer *dependency=[_cb dependencyForEngine:engine];
    NSArray *reads=self.currentReads;
    if (dependency) reads=[reads arrayByAddingObject:dependency];
    n=xeFinishBatch(arena.contents,n,engine,arena.gpuAddress,dependency.gpuAddress);
    XeBatchExec exec={XeBatchExecOpcode,sizeof(exec),engine,arena.resourceID,0,(uint32_t)n};
    xeRequire(xeBatchRange(&exec,arena.gpuAddress,arena.length));
    [_cb submitArena:arena exec:exec reads:reads writes:self.currentWrites];
}
- (void)blit:(nm_image)dst to:(MTLOrigin)to from:(nm_image)src origin:(MTLOrigin)from size:(MTLSize)size bpp:(unsigned)bpp color:(uint64_t)color {
    XeMTLNativeBuffer *arena=(id)[_cb.device newBufferWithLength:XeArenaSize options:0];
    xeRequire(arena.contents!=NULL);
    size_t n=xeBlitPacket(arena.contents,dst,to,src,from,size,bpp,color);
    [self submit:arena bytes:n engine:XeMICopy];
    [_reads removeAllObjects]; [_writes removeAllObjects];
}
- (void)buffer:(id<MTLBuffer>)b offset:(NSUInteger)o slot:(NSUInteger)i stage:(unsigned)s {
    xeRequire(s<3 && i<XeStageBuffers && (!b || (o<b.length && b.device==_cb.device)));
    [_stageBuffers[s] replacePointerAtIndex:i withPointer:(__bridge void *)b];
    bindings.stages[s].buffers[i]=b ? (nm_range){b.gpuAddress+o,b.length-o}:(nm_range){0};
    // Conservative for A64 pointer aliases. Draw attachments precede shader resources.
    [_writes bind:b at:XeAttachmentSlots+s*XeStageBuffers+i];
}
- (void)bufferOffset:(NSUInteger)o slot:(NSUInteger)i stage:(unsigned)s {
    xeRequire(s<3 && i<XeStageBuffers);
    id<MTLBuffer> b=(__bridge id)[_stageBuffers[s] pointerAtIndex:i];
    xeRequire(b && o<b.length);
    bindings.stages[s].buffers[i]=(nm_range){b.gpuAddress+o,b.length-o};
}
- (void)bytes:(const void *)bytes length:(NSUInteger)n slot:(NSUInteger)i stage:(unsigned)s {
    xeRequire(bytes && n && n<=4096);
    id<MTLBuffer> b=[_cb.device newBufferWithBytes:bytes length:n options:0];
    xeRequire(b!=nil);
    if (!_cb.retainedReferences) [_cb keepDriverBuffer:b];
    [self buffer:b offset:0 slot:i stage:s];
}
- (void)texture:(XeMTLNativeTexture *)t slot:(NSUInteger)i stage:(unsigned)s {
    xeRequire(i<XeTextureSlots && (!t || t.device==_cb.device));
    bindings.stages[s].textures[i]=t ? t.image:(nm_image){0};
    if (s==2) [_writes bind:t at:XeAttachmentSlots+3*XeStageBuffers+i];
    else [_reads bind:t at:s*XeTextureSlots+i];
}
- (void)sampler:(XeMTLSamplerState *)sampler slot:(NSUInteger)i stage:(unsigned)s {
    xeRequire(i<16 && !sampler.linearMip);
    bindings.stages[s].samplers[i]=!sampler ? NM_UNBOUND:sampler.linear ? NM_LINEAR:NM_NEAREST;
    bindings.stages[s].sampler_state[i]=sampler.descriptor;
}
- (void)encode:(unsigned)local slm:(unsigned)slm {
    [self encodeThreads:MTLSizeMake(local,1,1) slm:slm];
}
- (void)encodeThreads:(MTLSize)threads slm:(unsigned)slm {
    xeRequire(_program!=nil);
    BOOL render=_program.fragment!=nil;
    const nm_pipeline *p=render ? ((XeMTLRenderPipelineState *)_pipeline)->_generic :
        [_program variantForThreads:threads primary:((XeMTLComputePipelineState *)_pipeline)->_generic
                            partial:bindings.grid_threads[0]!=0];
    xeRequire(p!=NULL);
    XeMTLNativeBuffer *arena=(id)[_cb.device newBufferWithLength:XeArenaSize options:0];
    nm_pipeline dispatch;
    xeRequire(arena.contents && nm_rebase_dispatch(&dispatch,p,arena.gpuAddress)==NM_OK);
    NSArray *reads=self.currentReads, *writes=self.currentWrites;
    NSUInteger readCount=reads.count, count=readCount+writes.count;
    // Stage buffers, compute textures, attachments, render textures and the index slot.
    nm_range ranges[3*XeStageBuffers+XeTextureSlots+XeAttachmentSlots+XeIndexSlot+1];
    xeRequire(count<=sizeof(ranges)/sizeof(*ranges));
    nm_va vm={.base=arena.gpuAddress,.end=1ull<<48,.live=ranges,.capacity=count};
    for (NSUInteger i=0; i<count; ++i) {
        id r=i<readCount ? reads[i] : writes[i-readCount];
        nm_range range=[r respondsToSelector:@selector(image)] ? [(XeMTLNativeTexture *)r image].memory :
            (nm_range){[(id<MTLBuffer>)r gpuAddress],[(id<MTLBuffer>)r length]};
        size_t j=vm.count++;
        while (j && vm.live[j-1].va>range.va) { vm.live[j]=vm.live[j-1]; j--; }
        vm.live[j]=range;
    }
    bindings.vm=&vm;
    size_t n=0;
    dispatch.cs.shared_bytes+=slm;
    nm_status result=nm_encode(&dispatch,&bindings,arena.contents,arena.length,&n);
    bindings.vm=NULL;
    if (result) [NSException raise:NSInvalidArgumentException format:@"nm_encode failed (%u)",result];
    [self submit:arena bytes:n engine:render ? XeMIRender:XeMICompute];
}
@end
