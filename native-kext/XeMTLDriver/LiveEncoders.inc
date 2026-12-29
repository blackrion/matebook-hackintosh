// SPDX-License-Identifier: MIT
static nm_image xeLinear(id<MTLBuffer> b,NSUInteger offset,NSUInteger row,MTLSize size,unsigned bpp) {
    xeRequire(b && size.depth==1 && size.width && size.width<=16384 && size.height && size.height<=16384 &&
        row>=size.width*bpp && row<=262144 && offset<=b.length && (size.height-1)*row+size.width*bpp<=b.length-offset);
    return (nm_image){.memory={b.gpuAddress+offset,b.length-offset},.width=(unsigned)size.width,.height=(unsigned)size.height,.pitch=(unsigned)row};
}
@interface XeMTLNativeBlitEncoder : MTLIOAccelBlitCommandEncoder <MTLBlitCommandEncoder>
@property(nonatomic,strong) XeLivePass *pass;
@end
@implementation XeMTLNativeBlitEncoder
- (void)linear:(id<MTLBuffer>)src offset:(NSUInteger)a to:(id<MTLBuffer>)dst offset:(NSUInteger)b bytes:(NSUInteger)n value:(uint8_t)v {
    xeRequire(dst && b<=dst.length && n<=dst.length-b && (!src || (a<=src.length && n<=src.length-a)));
    while (n) {
        NSUInteger w=MIN(n,16384ul),h=MIN(n/w,16384ul);
        MTLSize size=MTLSizeMake(w,h,1);
        if (src) [_pass.reads addObject:src];
        [_pass.writes addObject:dst];
        [_pass blit:xeLinear(dst,b,w,size,1) to:(MTLOrigin){} from:src ? xeLinear(src,a,w,size,1):(nm_image){}
             origin:(MTLOrigin){} size:size bpp:1 color:v];
        n-=w*h; a+=w*h; b+=w*h;
    }
}
- (void)copyFromBuffer:(id<MTLBuffer>)src sourceOffset:(NSUInteger)a toBuffer:(id<MTLBuffer>)dst destinationOffset:(NSUInteger)b size:(NSUInteger)n {
    xeRequire(src!=nil); [self linear:src offset:a to:dst offset:b bytes:n value:0];
}
- (void)fillBuffer:(id<MTLBuffer>)dst range:(NSRange)r value:(uint8_t)v {
    [self linear:nil offset:0 to:dst offset:r.location bytes:r.length value:v];
}
- (void)copyFromTexture:(id<MTLTexture>)src sourceSlice:(NSUInteger)s sourceLevel:(NSUInteger)l sourceOrigin:(MTLOrigin)o
    sourceSize:(MTLSize)size toTexture:(id<MTLTexture>)dst destinationSlice:(NSUInteger)t destinationLevel:(NSUInteger)m destinationOrigin:(MTLOrigin)q {
    XeMTLNativeTexture *a=(id)src,*b=(id)dst;
    xeRequire(!(s|l|t|m) && a && b && a.pixelBytes==b.pixelBytes);
    [_pass.reads addObject:a]; [_pass.writes addObject:b];
    [_pass blit:b.image to:q from:a.image origin:o size:size bpp:a.pixelBytes color:0];
}
- (void)copyFromTexture:(id<MTLTexture>)src toTexture:(id<MTLTexture>)dst {
    [self copyFromTexture:src sourceSlice:0 sourceLevel:0 sourceOrigin:(MTLOrigin){} sourceSize:MTLSizeMake(src.width,src.height,1)
        toTexture:dst destinationSlice:0 destinationLevel:0 destinationOrigin:(MTLOrigin){}];
}
- (void)copyFromBuffer:(id<MTLBuffer>)src sourceOffset:(NSUInteger)a sourceBytesPerRow:(NSUInteger)row sourceBytesPerImage:(NSUInteger)i
    sourceSize:(MTLSize)size toTexture:(id<MTLTexture>)dst destinationSlice:(NSUInteger)t destinationLevel:(NSUInteger)m destinationOrigin:(MTLOrigin)q {
    XeMTLNativeTexture *b=(id)dst;
    xeRequire(!(t|m) && b);
    [_pass.reads addObject:src]; [_pass.writes addObject:b];
    [_pass blit:b.image to:q from:xeLinear(src,a,row,size,b.pixelBytes) origin:(MTLOrigin){} size:size bpp:b.pixelBytes color:0];
}
- (void)copyFromTexture:(id<MTLTexture>)src sourceSlice:(NSUInteger)s sourceLevel:(NSUInteger)l sourceOrigin:(MTLOrigin)o
    sourceSize:(MTLSize)size toBuffer:(id<MTLBuffer>)dst destinationOffset:(NSUInteger)b destinationBytesPerRow:(NSUInteger)row destinationBytesPerImage:(NSUInteger)i {
    XeMTLNativeTexture *a=(id)src;
    xeRequire(!(s|l) && a);
    [_pass.reads addObject:a]; [_pass.writes addObject:dst];
    [_pass blit:xeLinear(dst,b,row,size,a.pixelBytes) to:(MTLOrigin){} from:a.image origin:o size:size bpp:a.pixelBytes color:0];
}
- (void)copyFromBuffer:(id<MTLBuffer>)src sourceOffset:(NSUInteger)a sourceBytesPerRow:(NSUInteger)row sourceBytesPerImage:(NSUInteger)i
    sourceSize:(MTLSize)size toTexture:(id<MTLTexture>)dst destinationSlice:(NSUInteger)t destinationLevel:(NSUInteger)m destinationOrigin:(MTLOrigin)q
    options:(MTLBlitOption)options {
    xeRequire(options==MTLBlitOptionNone);
    [self copyFromBuffer:src sourceOffset:a sourceBytesPerRow:row sourceBytesPerImage:i sourceSize:size
        toTexture:dst destinationSlice:t destinationLevel:m destinationOrigin:q];
}
- (void)copyFromTexture:(id<MTLTexture>)src sourceSlice:(NSUInteger)s sourceLevel:(NSUInteger)l sourceOrigin:(MTLOrigin)o
    sourceSize:(MTLSize)size toBuffer:(id<MTLBuffer>)dst destinationOffset:(NSUInteger)b destinationBytesPerRow:(NSUInteger)row destinationBytesPerImage:(NSUInteger)i
    options:(MTLBlitOption)options {
    xeRequire(options==MTLBlitOptionNone);
    [self copyFromTexture:src sourceSlice:s sourceLevel:l sourceOrigin:o sourceSize:size
        toBuffer:dst destinationOffset:b destinationBytesPerRow:row destinationBytesPerImage:i];
}
- (void)generateMipmapsForTexture:(id<MTLTexture>)texture {
    xeRequire(texture && texture.mipmapLevelCount==1);
}
@end

@interface XeMTLNativeComputeEncoder : MTLIOAccelComputeCommandEncoder <MTLComputeCommandEncoder, MTLComputeCommandEncoderSPI, MTLCommandEncoderSPI>
@property(nonatomic,strong) XeLivePass *pass;
@end
@implementation XeMTLNativeComputeEncoder {
    unsigned _slm[31];
}
- (void)setComputePipelineState:(id<MTLComputePipelineState>)p { _pass.pipeline=p; }
- (void)setBuffer:(id<MTLBuffer>)b offset:(NSUInteger)o atIndex:(NSUInteger)i { [_pass buffer:b offset:o slot:i stage:2]; }
- (void)setBufferOffset:(NSUInteger)o atIndex:(NSUInteger)i { [_pass bufferOffset:o slot:i stage:2]; }
- (void)setBuffers:(const id<MTLBuffer> __unsafe_unretained *)b offsets:(const NSUInteger *)o withRange:(NSRange)r {
    xeRequire(!r.length || (b && o));
    for (NSUInteger j=0;j<r.length;j++) [self setBuffer:b[j] offset:o[j] atIndex:r.location+j];
}
- (void)setBytes:(const void *)b length:(NSUInteger)n atIndex:(NSUInteger)i { [_pass bytes:b length:n slot:i stage:2]; }
- (void)setTexture:(id<MTLTexture>)t atIndex:(NSUInteger)i { [_pass texture:(id)t slot:i stage:2]; }
- (void)setTextures:(const id<MTLTexture> __unsafe_unretained *)t withRange:(NSRange)r {
    xeRequire(!r.length || t);
    for (NSUInteger j=0;j<r.length;j++) [self setTexture:t[j] atIndex:r.location+j];
}
- (void)setSamplerState:(id<MTLSamplerState>)s atIndex:(NSUInteger)i { [_pass sampler:(id)s slot:i stage:2]; }
- (void)setSamplerStates:(const id<MTLSamplerState> __unsafe_unretained *)s withRange:(NSRange)r {
    xeRequire(!r.length || s);
    for (NSUInteger j=0;j<r.length;j++) [self setSamplerState:s[j] atIndex:r.location+j];
}
- (void)setSamplerState:(id<MTLSamplerState>)s lodMinClamp:(float)lo lodMaxClamp:(float)hi atIndex:(NSUInteger)i {
    xeRequire(!s || (lo<=0.0f && hi>=0.0f));
    [self setSamplerState:s atIndex:i];
}
- (void)setSamplerStates:(const id<MTLSamplerState> __unsafe_unretained *)s lodMinClamps:(const float *)lo
    lodMaxClamps:(const float *)hi withRange:(NSRange)r {
    xeRequire(!r.length || (s && lo && hi));
    for (NSUInteger j=0;j<r.length;j++) [self setSamplerState:s[j] lodMinClamp:lo[j] lodMaxClamp:hi[j] atIndex:r.location+j];
}
- (void)setImageblockWidth:(NSUInteger)w height:(NSUInteger)h { (void)w; (void)h; xeRequire(NO); }
- (void)setStageInRegion:(MTLRegion)region { (void)region; xeRequire(NO); }
- (void)setStageInRegionWithIndirectBuffer:(id<MTLBuffer>)b indirectBufferOffset:(NSUInteger)o { (void)b; (void)o; xeRequire(NO); }
- (void)dispatchThreadgroupsWithIndirectBuffer:(id<MTLBuffer>)b indirectBufferOffset:(NSUInteger)o threadsPerThreadgroup:(MTLSize)t {
    (void)b; (void)o; (void)t; xeRequire(NO);
}
- (id)newKernelDebugInfo { return nil; }
- (void)setThreadgroupMemoryLength:(NSUInteger)n atIndex:(NSUInteger)i {
    xeRequire(i<31 && n<=XeMaxThreadgroupMemory && n%16==0); _slm[i]=(unsigned)n;
}
- (void)encodeGroups:(MTLSize)g threads:(MTLSize)t partialGrid:(MTLSize)grid {
    xeRequire(!_pass.program.fragment && t.width && t.height && t.depth &&
        t.width<=XeMaxThreadsPerGroup && t.height<=XeMaxThreadsPerGroup && t.depth<=XeMaxThreadsPerGroup &&
        t.width*t.height*t.depth<=XeMaxThreadsPerGroup && g.width<=65535 && g.height<=65535 && g.depth<=65535);
    if (!g.width || !g.height || !g.depth) return;
    unsigned total=0;
    for (unsigned i=0;i<31;i++) total+=_slm[i];
    xeRequire(total<=XeMaxThreadgroupMemory && !(grid.width && total));
    _pass->bindings.grid_threads[0]=(uint32_t)grid.width;
    _pass->bindings.grid_threads[1]=(uint32_t)grid.height;
    _pass->bindings.grid_threads[2]=(uint32_t)grid.depth;
    _pass->bindings.groups[0]=(unsigned)g.width;
    _pass->bindings.groups[1]=(unsigned)g.height;
    _pass->bindings.groups[2]=(unsigned)g.depth;
    [_pass encodeThreads:t slm:total];
}
- (void)dispatchThreadgroups:(MTLSize)g threadsPerThreadgroup:(MTLSize)t {
    [self encodeGroups:g threads:t partialGrid:(MTLSize){}];
}
- (void)dispatchThreads:(MTLSize)g threadsPerThreadgroup:(MTLSize)t {
    xeRequire(t.width && t.height && t.depth);
    if (!g.width || !g.height || !g.depth) return;
    BOOL partial=g.width%t.width || g.height%t.height || g.depth%t.depth;
    MTLSize groups=MTLSizeMake(1+(g.width-1)/t.width,1+(g.height-1)/t.height,1+(g.depth-1)/t.depth);
    [self encodeGroups:groups threads:t partialGrid:partial ? g:(MTLSize){}];
}
@end

@interface XeLiveDepth : _MTLDepthStencilState <MTLDepthStencilState, MTLDepthStencilStateSPI>
@property(nonatomic,strong) id<MTLDevice> mockDevice;
@property(nonatomic,copy) MTLDepthStencilDescriptor *descriptor;
- (instancetype)initWithXeDevice:(id<MTLDevice>)dev descriptor:(MTLDepthStencilDescriptor *)d;
@end
@implementation XeLiveDepth
- (instancetype)initWithXeDevice:(id<MTLDevice>)dev descriptor:(MTLDepthStencilDescriptor *)d {
    Class base=objc_getClass("_MTLDevice");
    if (dev && base && [dev isKindOfClass:base]) {
        if ((self=[super initWithDevice:dev depthStencilDescriptor:d])) _descriptor=[d copy];
        return self;
    }
    if ((self=[super init])) { _mockDevice=dev; _descriptor=[d copy]; }
    return self;
}
- (id<MTLDevice>)device { return _mockDevice ?: [super device]; }
- (NSString *)label { return _mockDevice ? _descriptor.label : [super label]; }
@end
@interface XeMTLNativeRenderEncoder : MTLIOAccelRenderCommandEncoder <MTLRenderCommandEncoder, MTLRenderCommandEncoderSPI, MTLCommandEncoderSPI>
@property(nonatomic,strong) XeLivePass *pass;
- (void)attachments:(MTLRenderPassDescriptor *)d;
@end
@implementation XeMTLNativeRenderEncoder {
    MTLPixelFormat _formats[XeColorTargets];
    MTLDepthStencilDescriptor *_depth;
}
- (void)attachments:(MTLRenderPassDescriptor *)d {
    nm_bindings *b=&_pass->bindings;
    for (unsigned i=XeColorTargets;i<8;i++) xeRequire(!d.colorAttachments[i].texture);
    for (unsigned i=0;i<XeColorTargets+2;i++) {
        MTLRenderPassAttachmentDescriptor *a=i<XeColorTargets ? (id)d.colorAttachments[i]:i==XeColorTargets ? (id)d.depthAttachment:d.stencilAttachment;
        XeMTLNativeTexture *t=(id)a.texture;
        if (!t) continue;
        xeRequire(!a.level && !a.slice && !a.depthPlane && !a.resolveTexture);
        nm_image im=t.image;
        if (i==0) b->viewport=b->scissor=(nm_rect){0,0,im.width,im.height};
        if (i<XeColorTargets) { b->color_attachments[i]=im; _formats[i]=t.pixelFormat; }
        else {
            xeRequire(im.width==b->color_attachments[0].width && im.height==b->color_attachments[0].height);
            if (i==XeColorTargets) {
                xeRequire(t.pixelFormat==MTLPixelFormatDepth32Float);
                b->depth=im.memory;
            } else {
                xeRequire(t.pixelFormat==MTLPixelFormatStencil8);
                b->stencil=im.memory;
            }
        }
        if (a.loadAction==MTLLoadActionClear) {
            uint64_t value=i<XeColorTargets ? xeClearColor(im.format,d.colorAttachments[i].clearColor):
                i==XeColorTargets ? xeClearColor(NM_R32F,MTLClearColorMake(d.depthAttachment.clearDepth,0,0,0)):d.stencilAttachment.clearStencil;
            [_pass.writes addObject:t];
            [_pass blit:im to:(MTLOrigin){} from:(nm_image){} origin:(MTLOrigin){} size:MTLSizeMake(im.width,im.height,1) bpp:t.pixelBytes color:value];
        }
    }
    for (unsigned i=0;i<XeColorTargets;i++) if (d.colorAttachments[i].texture) [_pass.writes addObject:d.colorAttachments[i].texture];
    if (d.depthAttachment.texture) [_pass.writes addObject:d.depthAttachment.texture];
    if (d.stencilAttachment.texture) [_pass.writes addObject:d.stencilAttachment.texture];
}
- (void)setRenderPipelineState:(id<MTLRenderPipelineState>)p {
    _pass.pipeline=p;
    XeLiveProgram *program=_pass.program;
    xeRequire(program.fragment && !memcmp(_formats,program->formats,sizeof(_formats)));
    memcpy(_pass->bindings.targets,program->blend,sizeof(program->blend));
    _pass->bindings.independent_blend=true;
}
- (void)setViewport:(MTLViewport)v {
    xeRequire(v.originX>=0 && v.originY>=0 && v.width>0 && v.height>0 && v.originX+v.width<=16384 && v.originY+v.height<=16384 &&
        v.znear==0 && v.zfar==1 && floor(v.originX)==v.originX && floor(v.originY)==v.originY && floor(v.width)==v.width && floor(v.height)==v.height);
    _pass->bindings.viewport=(nm_rect){v.originX,v.originY,v.width,v.height};
}
- (void)setScissorRect:(MTLScissorRect)r {
    xeRequire(r.x<16384 && r.y<16384 && r.width<=16384 && r.height<=16384);
    _pass->bindings.scissor=(nm_rect){r.x,r.y,r.width,r.height};
}
- (void)setCullMode:(MTLCullMode)c { xeRequire(c<=MTLCullModeBack); _pass->bindings.cull=(unsigned)c; }
- (void)setFrontFacingWinding:(MTLWinding)w {
    xeRequire(w<=MTLWindingCounterClockwise);
    _pass->bindings.ccw_front=w==MTLWindingCounterClockwise;
}
- (void)setTriangleFillMode:(MTLTriangleFillMode)m {
    xeRequire(m<=MTLTriangleFillModeLines);
    _pass->bindings.wireframe=m==MTLTriangleFillModeLines;
}
- (void)setDepthClipMode:(MTLDepthClipMode)m {
    xeRequire(m<=MTLDepthClipModeClamp);
    _pass->bindings.depth_clamp=m==MTLDepthClipModeClamp;
}
- (void)setDepthBias:(float)bias slopeScale:(float)scale clamp:(float)clamp {
    xeRequire(isfinite(bias) && isfinite(scale) && isfinite(clamp));
    _pass->bindings.depth_bias=bias;
    _pass->bindings.depth_slope=scale;
    _pass->bindings.depth_bias_clamp=clamp;
}
- (void)setDepthTestMinBound:(float)lo maxBound:(float)hi { xeRequire(lo<=0.0f && hi>=1.0f); }
- (void)setLineWidth:(float)w { xeRequire(w==1.0f); }
- (void)setBlendColorRed:(float)r green:(float)g blue:(float)b alpha:(float)a {
    xeRequire(r==0.0f && g==0.0f && b==0.0f && a==0.0f);
}
- (void)setViewports:(const MTLViewport *)v count:(NSUInteger)n { xeRequire(v && n==1); [self setViewport:v[0]]; }
- (void)setScissorRects:(const MTLScissorRect *)r count:(NSUInteger)n { xeRequire(r && n==1); [self setScissorRect:r[0]]; }
- (void)setDepthStencilState:(id<MTLDepthStencilState>)d {
    xeRequire(!d || ([d isKindOfClass:XeLiveDepth.class] && d.device==_pass.cb.device));
    _depth=[(XeLiveDepth *)d descriptor];
}
- (void)setStencilReferenceValue:(uint32_t)v { _pass->bindings.stencil_reference=(uint8_t)v; }
- (void)setStencilFrontReferenceValue:(uint32_t)f backReferenceValue:(uint32_t)b {
    xeRequire(f==b); [self setStencilReferenceValue:f];
}
- (void)setVertexBuffer:(id<MTLBuffer>)b offset:(NSUInteger)o atIndex:(NSUInteger)i { [_pass buffer:b offset:o slot:i stage:0]; }
- (void)setVertexBufferOffset:(NSUInteger)o atIndex:(NSUInteger)i { [_pass bufferOffset:o slot:i stage:0]; }
- (void)setVertexBuffers:(const id<MTLBuffer> __unsafe_unretained *)b offsets:(const NSUInteger *)o withRange:(NSRange)r {
    xeRequire(!r.length || (b && o));
    for (NSUInteger j=0;j<r.length;j++) [self setVertexBuffer:b[j] offset:o[j] atIndex:r.location+j];
}
- (void)setFragmentBuffer:(id<MTLBuffer>)b offset:(NSUInteger)o atIndex:(NSUInteger)i { [_pass buffer:b offset:o slot:i stage:1]; }
- (void)setFragmentBufferOffset:(NSUInteger)o atIndex:(NSUInteger)i { [_pass bufferOffset:o slot:i stage:1]; }
- (void)setFragmentBuffers:(const id<MTLBuffer> __unsafe_unretained *)b offsets:(const NSUInteger *)o withRange:(NSRange)r {
    xeRequire(!r.length || (b && o));
    for (NSUInteger j=0;j<r.length;j++) [self setFragmentBuffer:b[j] offset:o[j] atIndex:r.location+j];
}
- (void)setVertexBytes:(const void *)p length:(NSUInteger)n atIndex:(NSUInteger)i { [_pass bytes:p length:n slot:i stage:0]; }
- (void)setFragmentBytes:(const void *)p length:(NSUInteger)n atIndex:(NSUInteger)i { [_pass bytes:p length:n slot:i stage:1]; }
- (void)setVertexTexture:(id<MTLTexture>)t atIndex:(NSUInteger)i { [_pass texture:(id)t slot:i stage:0]; }
- (void)setVertexTextures:(const id<MTLTexture> __unsafe_unretained *)t withRange:(NSRange)r {
    xeRequire(!r.length || t);
    for (NSUInteger j=0;j<r.length;j++) [self setVertexTexture:t[j] atIndex:r.location+j];
}
- (void)setFragmentTexture:(id<MTLTexture>)t atIndex:(NSUInteger)i { [_pass texture:(id)t slot:i stage:1]; }
- (void)setFragmentTextures:(const id<MTLTexture> __unsafe_unretained *)t withRange:(NSRange)r {
    xeRequire(!r.length || t);
    for (NSUInteger j=0;j<r.length;j++) [self setFragmentTexture:t[j] atIndex:r.location+j];
}
- (void)setVertexSamplerState:(id<MTLSamplerState>)s atIndex:(NSUInteger)i { [_pass sampler:(id)s slot:i stage:0]; }
- (void)setVertexSamplerStates:(const id<MTLSamplerState> __unsafe_unretained *)s withRange:(NSRange)r {
    xeRequire(!r.length || s);
    for (NSUInteger j=0;j<r.length;j++) [self setVertexSamplerState:s[j] atIndex:r.location+j];
}
- (void)setVertexSamplerState:(id<MTLSamplerState>)s lodMinClamp:(float)lo lodMaxClamp:(float)hi atIndex:(NSUInteger)i {
    xeRequire(!s || (lo<=0.0f && hi>=0.0f));
    [self setVertexSamplerState:s atIndex:i];
}
- (void)setVertexSamplerStates:(const id<MTLSamplerState> __unsafe_unretained *)s lodMinClamps:(const float *)lo
    lodMaxClamps:(const float *)hi withRange:(NSRange)r {
    xeRequire(!r.length || (s && lo && hi));
    for (NSUInteger j=0;j<r.length;j++) [self setVertexSamplerState:s[j] lodMinClamp:lo[j] lodMaxClamp:hi[j] atIndex:r.location+j];
}
- (void)setFragmentSamplerState:(id<MTLSamplerState>)s atIndex:(NSUInteger)i { [_pass sampler:(id)s slot:i stage:1]; }
- (void)setFragmentSamplerStates:(const id<MTLSamplerState> __unsafe_unretained *)s withRange:(NSRange)r {
    xeRequire(!r.length || s);
    for (NSUInteger j=0;j<r.length;j++) [self setFragmentSamplerState:s[j] atIndex:r.location+j];
}
- (void)setFragmentSamplerState:(id<MTLSamplerState>)s lodMinClamp:(float)lo lodMaxClamp:(float)hi atIndex:(NSUInteger)i {
    xeRequire(!s || (lo<=0.0f && hi>=0.0f));
    [self setFragmentSamplerState:s atIndex:i];
}
- (void)setFragmentSamplerStates:(const id<MTLSamplerState> __unsafe_unretained *)s lodMinClamps:(const float *)lo
    lodMaxClamps:(const float *)hi withRange:(NSRange)r {
    xeRequire(!r.length || (s && lo && hi));
    for (NSUInteger j=0;j<r.length;j++) [self setFragmentSamplerState:s[j] lodMinClamp:lo[j] lodMaxClamp:hi[j] atIndex:r.location+j];
}
- (void)draw:(MTLPrimitiveType)type count:(NSUInteger)n instances:(NSUInteger)instances {
    xeRequire((type==MTLPrimitiveTypeTriangle || type==MTLPrimitiveTypeTriangleStrip) && n<=65536 && instances && instances<=UINT32_MAX);
    nm_bindings *b=&_pass->bindings;
    xeRequire(_pass.program.depth==!!b->depth.va && _pass.program.stencil==!!b->stencil.va &&
              _pass.program.stencil==(_depth.frontFaceStencil.stencilCompareFunction==MTLCompareFunctionEqual));
    b->depth_compare=_depth ? (nm_compare)_depth.depthCompareFunction : NM_ALWAYS;
    b->depth_write=_depth.depthWriteEnabled;
    b->depth_test=b->depth_write || b->depth_compare!=NM_ALWAYS;
    xeRequire(!b->depth_test || _pass.program.depth);
    _pass->bindings.strip=type==MTLPrimitiveTypeTriangleStrip;
    _pass->bindings.vertices=(unsigned)n;
    _pass->bindings.instances=(unsigned)instances;
    [_pass encode:64 slm:0];
}
- (void)drawPrimitives:(MTLPrimitiveType)t vertexStart:(NSUInteger)start vertexCount:(NSUInteger)n instanceCount:(NSUInteger)instances {
    xeRequire(start<=UINT32_MAX);
    _pass->bindings.first_vertex=(uint32_t)start;
    [_pass.reads bind:nil at:XeIndexSlot];
    _pass->bindings.index_type=NM_DIRECT;
    [self draw:t count:n instances:instances];
}
- (void)drawPrimitives:(MTLPrimitiveType)t vertexStart:(NSUInteger)start vertexCount:(NSUInteger)n {
    [self drawPrimitives:t vertexStart:start vertexCount:n instanceCount:1];
}
- (void)drawPrimitives:(MTLPrimitiveType)t vertexStart:(NSUInteger)start vertexCount:(NSUInteger)n
    instanceCount:(NSUInteger)instances baseInstance:(NSUInteger)base {
    xeRequire(base==0);
    [self drawPrimitives:t vertexStart:start vertexCount:n instanceCount:instances];
}
- (void)drawIndexedPrimitives:(MTLPrimitiveType)t indexCount:(NSUInteger)n indexType:(MTLIndexType)type indexBuffer:(id<MTLBuffer>)b
    indexBufferOffset:(NSUInteger)o instanceCount:(NSUInteger)instances {
    xeRequire(b && o<b.length && type<=MTLIndexTypeUInt32);
    [_pass.reads bind:b at:XeIndexSlot];
    _pass->bindings.first_vertex=0;
    _pass->bindings.indices=(nm_range){b.gpuAddress+o,b.length-o};
    _pass->bindings.index_type=type==MTLIndexTypeUInt16 ? NM_U16:NM_U32;
    [self draw:t count:n instances:instances];
}
- (void)drawIndexedPrimitives:(MTLPrimitiveType)t indexCount:(NSUInteger)n indexType:(MTLIndexType)type indexBuffer:(id<MTLBuffer>)b indexBufferOffset:(NSUInteger)o {
    [self drawIndexedPrimitives:t indexCount:n indexType:type indexBuffer:b indexBufferOffset:o instanceCount:1];
}
- (void)drawIndexedPrimitives:(MTLPrimitiveType)t indexCount:(NSUInteger)n indexType:(MTLIndexType)type indexBuffer:(id<MTLBuffer>)b
    indexBufferOffset:(NSUInteger)o instanceCount:(NSUInteger)instances baseVertex:(NSInteger)baseV baseInstance:(NSUInteger)baseI {
    xeRequire(baseV==0 && baseI==0);
    [self drawIndexedPrimitives:t indexCount:n indexType:type indexBuffer:b indexBufferOffset:o instanceCount:instances];
}
- (NSUInteger)tileWidth { return 0; }
- (NSUInteger)tileHeight { return 0; }
- (void)addSplitHandler:(void (^)(id<MTLRenderCommandEncoder>, NSUInteger))handler { (void)handler; }
- (void)setVertexAmplificationMode:(NSUInteger)mode value:(NSUInteger)value { xeRequire(!mode && !value); }
- (void)setVisibilityResultMode:(MTLVisibilityResultMode)m offset:(NSUInteger)o { xeRequire(m==MTLVisibilityResultModeDisabled && !o); }
- (void)drawPrimitives:(MTLPrimitiveType)t indirectBuffer:(id<MTLBuffer>)b indirectBufferOffset:(NSUInteger)o { (void)t; (void)b; (void)o; xeRequire(NO); }
- (void)drawIndexedPrimitives:(MTLPrimitiveType)t indexType:(MTLIndexType)it indexBuffer:(id<MTLBuffer>)ib indexBufferOffset:(NSUInteger)io
    indirectBuffer:(id<MTLBuffer>)b indirectBufferOffset:(NSUInteger)o { (void)t; (void)it; (void)ib; (void)io; (void)b; (void)o; xeRequire(NO); }
- (void)setTessellationFactorBuffer:(id<MTLBuffer>)b offset:(NSUInteger)o instanceStride:(NSUInteger)s { (void)b; (void)o; (void)s; xeRequire(NO); }
- (void)setTessellationFactorScale:(float)s { (void)s; xeRequire(NO); }
- (void)drawPatches:(NSUInteger)n patchStart:(NSUInteger)s patchCount:(NSUInteger)c patchIndexBuffer:(id<MTLBuffer>)pib
    patchIndexBufferOffset:(NSUInteger)pio instanceCount:(NSUInteger)ic baseInstance:(NSUInteger)bi {
    (void)n; (void)s; (void)c; (void)pib; (void)pio; (void)ic; (void)bi; xeRequire(NO);
}
- (void)drawPatches:(NSUInteger)n patchIndexBuffer:(id<MTLBuffer>)pib patchIndexBufferOffset:(NSUInteger)pio
    indirectBuffer:(id<MTLBuffer>)ib indirectBufferOffset:(NSUInteger)io { (void)n; (void)pib; (void)pio; (void)ib; (void)io; xeRequire(NO); }
- (void)drawIndexedPatches:(NSUInteger)n patchStart:(NSUInteger)s patchCount:(NSUInteger)c patchIndexBuffer:(id<MTLBuffer>)pib
    patchIndexBufferOffset:(NSUInteger)pio controlPointIndexBuffer:(id<MTLBuffer>)cpib controlPointIndexBufferOffset:(NSUInteger)cpio
    instanceCount:(NSUInteger)ic baseInstance:(NSUInteger)bi {
    (void)n; (void)s; (void)c; (void)pib; (void)pio; (void)cpib; (void)cpio; (void)ic; (void)bi; xeRequire(NO);
}
- (void)drawIndexedPatches:(NSUInteger)n patchIndexBuffer:(id<MTLBuffer>)pib patchIndexBufferOffset:(NSUInteger)pio
    controlPointIndexBuffer:(id<MTLBuffer>)cpib controlPointIndexBufferOffset:(NSUInteger)cpio
    indirectBuffer:(id<MTLBuffer>)ib indirectBufferOffset:(NSUInteger)io {
    (void)n; (void)pib; (void)pio; (void)cpib; (void)cpio; (void)ib; (void)io; xeRequire(NO);
}
- (void)setThreadgroupMemoryLength:(NSUInteger)l offset:(NSUInteger)o atIndex:(NSUInteger)i { (void)l; (void)o; (void)i; xeRequire(NO); }
- (void)setTileBytes:(const void *)p length:(NSUInteger)n atIndex:(NSUInteger)i { (void)p; (void)n; (void)i; xeRequire(NO); }
- (void)setTileBuffer:(id<MTLBuffer>)b offset:(NSUInteger)o atIndex:(NSUInteger)i { (void)b; (void)o; (void)i; xeRequire(NO); }
- (void)setTileBufferOffset:(NSUInteger)o atIndex:(NSUInteger)i { (void)o; (void)i; xeRequire(NO); }
- (void)setTileBuffers:(const id<MTLBuffer> __unsafe_unretained *)b offsets:(const NSUInteger *)o withRange:(NSRange)r { (void)b; (void)o; (void)r; xeRequire(NO); }
- (void)setTileTexture:(id<MTLTexture>)t atIndex:(NSUInteger)i { (void)t; (void)i; xeRequire(NO); }
- (void)setTileTextures:(const id<MTLTexture> __unsafe_unretained *)t withRange:(NSRange)r { (void)t; (void)r; xeRequire(NO); }
- (void)setTileSamplerState:(id<MTLSamplerState>)s atIndex:(NSUInteger)i { (void)s; (void)i; xeRequire(NO); }
- (void)setTileSamplerStates:(const id<MTLSamplerState> __unsafe_unretained *)s withRange:(NSRange)r { (void)s; (void)r; xeRequire(NO); }
- (void)setTileSamplerState:(id<MTLSamplerState>)s lodMinClamp:(float)lo lodMaxClamp:(float)hi atIndex:(NSUInteger)i { (void)s; (void)lo; (void)hi; (void)i; xeRequire(NO); }
- (void)setTileSamplerStates:(const id<MTLSamplerState> __unsafe_unretained *)s lodMinClamps:(const float *)lo
    lodMaxClamps:(const float *)hi withRange:(NSRange)r { (void)s; (void)lo; (void)hi; (void)r; xeRequire(NO); }
- (void)dispatchThreadsPerTile:(MTLSize)t { (void)t; xeRequire(NO); }
@end
