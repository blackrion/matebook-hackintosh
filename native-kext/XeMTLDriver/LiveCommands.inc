// SPDX-License-Identifier: MIT
@interface MTLIOAccelCommandQueue (XeCreate)
- (instancetype)initWithDevice:(id)d descriptor:(MTLCommandQueueDescriptor *)desc;
@end
@interface MTLIOAccelCommandBuffer (XeCreate)
- (instancetype)initWithQueue:(id)q retainedReferences:(BOOL)retain;
- (void)getCurrentKernelCommandBufferPointer:(void **)p end:(void **)end;
- (void)growKernelCommandBuffer:(NSUInteger)n;
- (void)setCurrentKernelCommandBufferPointer:(void *)p;
- (void)beginSegment:(void *)p;
- (void *)ioAccelResourceList;
- (void)endCurrentSegment;
@end
@interface _MTLCommandEncoder : _MTLObjectWithLabel @end
@interface MTLIOAccelCommandEncoder : _MTLCommandEncoder
- (instancetype)initWithCommandBuffer:(id)cb;
@end
@interface MTLIOAccelRenderCommandEncoder : MTLIOAccelCommandEncoder <MTLRenderCommandEncoder>
- (instancetype)initWithCommandBuffer:(id)cb descriptor:(MTLRenderPassDescriptor *)d;
@end
@interface MTLIOAccelComputeCommandEncoder : MTLIOAccelCommandEncoder <MTLComputeCommandEncoder> @end
@interface MTLIOAccelBlitCommandEncoder : MTLIOAccelCommandEncoder <MTLBlitCommandEncoder> @end

// AIR is retained because absolute pointer tables must be relinked whenever
// a dispatch gets a different arena. Never patch a cached instruction stream.
@interface XeLiveProgram : NSObject {
@public
    nm_vertex_layout attributes[16];
    nm_blend blend[4];
    MTLPixelFormat formats[4];
}
@property(nonatomic,strong) XeMTLFunction *first,*fragment;
@property(nonatomic,strong) id<MTLDevice> device;
@property(nonatomic,strong) XeMTLNativeBuffer *initial;
@property(nonatomic) BOOL depth,stencil;
@end
@implementation XeLiveProgram
- (nm_status)link:(nm_pipeline *)pipeline arena:(XeMTLNativeBuffer *)arena local:(unsigned)local {
    nm_va vm={.base=arena.gpuAddress};
    return nm_link_at(pipeline,&_first->_air,_fragment ? &_fragment->_air:NULL,attributes,_depth,_stencil,local,&vm);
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
        if (d.rasterSampleCount!=1 || !count || count>4 || !xeVertexLayout(d,program->attributes) ||
            (d.depthAttachmentPixelFormat && !program.depth) || (d.stencilAttachmentPixelFormat && !program.stencil)) return nil;
        for (unsigned i=0;i<count;i++) {
            MTLRenderPipelineColorAttachmentDescriptor *a=d.colorAttachments[i];
            nm_format fmt;
            if (!xePixel(a.pixelFormat,&fmt) || a.writeMask!=MTLColorWriteMaskAll || !reflectedBlend(a,program->blend+i)) return nil;
            program->formats[i]=a.pixelFormat;
        }
    }
    program.initial=(id)[dev newBufferWithLength:XeArenaSize options:0];
    nm_pipeline *linked=calloc(1,sizeof(*linked));
    if (!linked || !program.initial || [program link:linked arena:program.initial local:64]!=NM_OK) {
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

@interface XeMTLNativeCommandBuffer : MTLIOAccelCommandBuffer <MTLCommandBuffer>
- (XeMTLNativeBuffer *)dependencyForEngine:(unsigned)engine;
- (void)submitArena:(XeMTLNativeBuffer *)arena exec:(XeBatchExec)cmd reads:(NSArray *)reads writes:(NSArray *)writes;
@end
@interface XeMTLNativeCommandQueue : MTLIOAccelCommandQueue <MTLCommandQueue> @end
@implementation XeMTLNativeCommandQueue
- (id<MTLCommandBuffer>)commandBuffer { return [[XeMTLNativeCommandBuffer alloc] initWithQueue:self retainedReferences:YES]; }
- (id<MTLCommandBuffer>)commandBufferWithUnretainedReferences { return [[XeMTLNativeCommandBuffer alloc] initWithQueue:self retainedReferences:NO]; }
- (id<MTLCommandBuffer>)commandBufferWithDescriptor:(MTLCommandBufferDescriptor *)d {
    return [[XeMTLNativeCommandBuffer alloc] initWithQueue:self retainedReferences:d.retainedReferences];
}
@end

@interface XeLivePass : NSObject {
@public
    nm_bindings bindings;
}
@property(nonatomic,weak) XeMTLNativeCommandBuffer *cb;
@property(nonatomic,strong) NSMutableArray *reads,*writes;
@property(nonatomic,strong) id pipeline;
@property(nonatomic,strong) XeLiveProgram *program;
@end
@implementation XeLivePass
- (instancetype)init {
    if ((self=[super init])) { _reads=[NSMutableArray array]; _writes=[NSMutableArray array]; }
    return self;
}
- (void)setPipeline:(id)p {
    _program=objc_getAssociatedObject(p,&xeProgramKey);
    xeRequire(_program && _program.device==_cb.device);
    _pipeline=p;
}
- (void)submit:(XeMTLNativeBuffer *)arena bytes:(size_t)n engine:(unsigned)engine {
    XeMTLNativeBuffer *dependency=[_cb dependencyForEngine:engine];
    if (dependency) [_reads addObject:dependency];
    n=xeFinishBatch(arena.contents,n,engine,arena.gpuAddress,dependency.gpuAddress);
    XeBatchExec exec={XeBatchExecOpcode,sizeof(exec),engine,arena.resourceID,0,(uint32_t)n};
    xeRequire(xeBatchRange(&exec,arena.gpuAddress,arena.length));
    [_cb submitArena:arena exec:exec reads:_reads writes:_writes];
}
- (void)blit:(nm_image)dst to:(MTLOrigin)to from:(nm_image)src origin:(MTLOrigin)from size:(MTLSize)size bpp:(unsigned)bpp color:(uint64_t)color {
    XeMTLNativeBuffer *arena=(id)[_cb.device newBufferWithLength:XeArenaSize options:0];
    xeRequire(arena.contents!=NULL);
    size_t n=xeBlitPacket(arena.contents,dst,to,src,from,size,bpp,color);
    [self submit:arena bytes:n engine:XeMICopy];
    [_reads removeAllObjects]; [_writes removeAllObjects];
}
- (void)buffer:(id<MTLBuffer>)b offset:(NSUInteger)o slot:(NSUInteger)i stage:(unsigned)s {
    xeRequire(i<31 && (!b || (o<b.length && b.device==_cb.device)));
    bindings.stages[s].buffers[i]=b ? (nm_range){b.gpuAddress+o,b.length-o}:(nm_range){0};
    if (b) [_writes addObject:b]; // Conservative for A64 pointer aliases.
}
- (void)bytes:(const void *)bytes length:(NSUInteger)n slot:(NSUInteger)i stage:(unsigned)s {
    xeRequire(bytes && n && n<=4096);
    id<MTLBuffer> b=[_cb.device newBufferWithBytes:bytes length:n options:0];
    xeRequire(b!=nil);
    [self buffer:b offset:0 slot:i stage:s];
}
- (void)texture:(XeMTLNativeTexture *)t slot:(NSUInteger)i stage:(unsigned)s {
    xeRequire(i<16 && (!t || t.device==_cb.device));
    bindings.stages[s].textures[i]=t ? t.image:(nm_image){0};
    if (t) [(s==2 ? _writes:_reads) addObject:t];
}
- (void)sampler:(XeMTLSamplerState *)sampler slot:(NSUInteger)i stage:(unsigned)s {
    xeRequire(i<16 && !sampler.linearMip);
    bindings.stages[s].samplers[i]=!sampler ? NM_UNBOUND:sampler.linear ? NM_LINEAR:NM_NEAREST;
    bindings.stages[s].sampler_state[i]=sampler.descriptor;
}
- (void)encode:(unsigned)local slm:(unsigned)slm {
    xeRequire(_program!=nil);
    XeMTLNativeBuffer *arena=nil;
    @synchronized (_program) {
        if (local==64) { arena=_program.initial; _program.initial=nil; }
    }
    nm_pipeline tmp={};
    nm_pipeline *p=NULL;
    BOOL render=_program.fragment!=nil;
    if (arena) {
        if (render) p=((XeMTLRenderPipelineState *)_pipeline)->_generic;
        else p=((XeMTLComputePipelineState *)_pipeline)->_generic;
    } else {
        arena=(id)[_cb.device newBufferWithLength:XeArenaSize options:0];
        if (!arena || [_program link:&tmp arena:arena local:local]!=NM_OK) {
            nm_pipeline_free(&tmp); xeRequire(NO); return;
        }
        p=&tmp;
    }
    NSArray *all=[_reads arrayByAddingObjectsFromArray:_writes];
    NSMutableData *ranges=[NSMutableData dataWithLength:all.count*sizeof(nm_range)];
    nm_va vm={.base=arena.gpuAddress,.end=1ull<<48,.live=ranges.mutableBytes,.capacity=all.count};
    for (id r in all) {
        nm_range range=[r respondsToSelector:@selector(image)] ? [(XeMTLNativeTexture *)r image].memory :
            (nm_range){[(id<MTLBuffer>)r gpuAddress],[(id<MTLBuffer>)r length]};
        size_t j=vm.count++;
        while (j && vm.live[j-1].va>range.va) { vm.live[j]=vm.live[j-1]; j--; }
        vm.live[j]=range;
    }
    bindings.vm=&vm;
    size_t n=0;
    nm_pipeline dispatch=*p;
    dispatch.cs.shared_bytes+=slm;
    nm_status result=nm_encode(&dispatch,&bindings,arena.contents,arena.length,&n);
    bindings.vm=NULL;
    nm_pipeline_free(&tmp);
    if (result) [NSException raise:NSInvalidArgumentException format:@"nm_encode failed (%u)",result];
    [self submit:arena bytes:n engine:render ? XeMIRender:XeMICompute];
}
@end
