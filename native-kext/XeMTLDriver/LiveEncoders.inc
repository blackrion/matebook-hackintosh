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
@end

@interface XeMTLNativeComputeEncoder : MTLIOAccelComputeCommandEncoder <MTLComputeCommandEncoder>
@property(nonatomic,strong) XeLivePass *pass;
@end
@implementation XeMTLNativeComputeEncoder {
    unsigned _slm[31];
}
- (void)setComputePipelineState:(id<MTLComputePipelineState>)p { _pass.pipeline=p; }
- (void)setBuffer:(id<MTLBuffer>)b offset:(NSUInteger)o atIndex:(NSUInteger)i { [_pass buffer:b offset:o slot:i stage:2]; }
- (void)setBytes:(const void *)b length:(NSUInteger)n atIndex:(NSUInteger)i { [_pass bytes:b length:n slot:i stage:2]; }
- (void)setTexture:(id<MTLTexture>)t atIndex:(NSUInteger)i { [_pass texture:(id)t slot:i stage:2]; }
- (void)setSamplerState:(id<MTLSamplerState>)s atIndex:(NSUInteger)i { [_pass sampler:(id)s slot:i stage:2]; }
- (void)setThreadgroupMemoryLength:(NSUInteger)n atIndex:(NSUInteger)i {
    xeRequire(i<31 && n<=32768 && n%16==0); _slm[i]=(unsigned)n;
}
- (void)dispatchThreadgroups:(MTLSize)g threadsPerThreadgroup:(MTLSize)t {
    xeRequire(!_pass.program.fragment && t.width && t.width<=64 && t.height==1 && t.depth==1 &&
        g.width<=65535 && g.height<=65535 && g.depth<=65535);
    unsigned total=0;
    for (unsigned i=0;i<31;i++) total+=_slm[i];
    xeRequire(total<=32768);
    _pass->bindings.groups[0]=(unsigned)g.width;
    _pass->bindings.groups[1]=(unsigned)g.height;
    _pass->bindings.groups[2]=(unsigned)g.depth;
    [_pass encode:(unsigned)t.width slm:total];
}
- (void)dispatchThreads:(MTLSize)g threadsPerThreadgroup:(MTLSize)t {
    xeRequire(t.width && !(g.width%t.width));
    [self dispatchThreadgroups:MTLSizeMake(g.width/t.width,g.height,g.depth) threadsPerThreadgroup:t];
}
@end

@interface XeLiveDepth : NSObject <MTLDepthStencilState>
@property(nonatomic,strong) id<MTLDevice> device;
@property(nonatomic,copy) MTLDepthStencilDescriptor *descriptor;
@end
@implementation XeLiveDepth
- (NSString *)label { return _descriptor.label; }
- (MTLResourceID)gpuResourceID { return (MTLResourceID){}; }
@end
@interface XeMTLNativeRenderEncoder : MTLIOAccelRenderCommandEncoder <MTLRenderCommandEncoder>
@property(nonatomic,strong) XeLivePass *pass;
- (void)attachments:(MTLRenderPassDescriptor *)d;
@end
@implementation XeMTLNativeRenderEncoder {
    MTLPixelFormat _formats[4];
    MTLDepthStencilDescriptor *_depth;
}
- (void)attachments:(MTLRenderPassDescriptor *)d {
    nm_bindings *b=&_pass->bindings;
    for (unsigned i=0;i<6;i++) {
        MTLRenderPassAttachmentDescriptor *a=i<4 ? (id)d.colorAttachments[i]:i==4 ? (id)d.depthAttachment:d.stencilAttachment;
        XeMTLNativeTexture *t=(id)a.texture;
        if (!t) continue;
        xeRequire(!a.level && !a.slice && !a.depthPlane && !a.resolveTexture);
        nm_image im=t.image;
        if (i==0) b->viewport=b->scissor=(nm_rect){0,0,im.width,im.height};
        if (i<4) { b->color_attachments[i]=im; _formats[i]=t.pixelFormat; }
        else if (i==4) b->depth=im.memory;
        else b->stencil=im.memory;
        if (a.loadAction==MTLLoadActionClear) {
            uint64_t value=i<4 ? xeClearColor(im.format,d.colorAttachments[i].clearColor):
                i==4 ? xeClearColor(NM_R32F,MTLClearColorMake(d.depthAttachment.clearDepth,0,0,0)):d.stencilAttachment.clearStencil;
            [_pass.writes addObject:t];
            [_pass blit:im to:(MTLOrigin){} from:(nm_image){} origin:(MTLOrigin){} size:MTLSizeMake(im.width,im.height,1) bpp:t.pixelBytes color:value];
        }
    }
    for (unsigned i=0;i<4;i++) if (d.colorAttachments[i].texture) [_pass.writes addObject:d.colorAttachments[i].texture];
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
- (void)setDepthStencilState:(id<MTLDepthStencilState>)d {
    xeRequire(!d || ([d isKindOfClass:XeLiveDepth.class] && d.device==_pass.cb.device));
    _depth=[(XeLiveDepth *)d descriptor];
}
- (void)setStencilReferenceValue:(uint32_t)v { _pass->bindings.stencil_reference=(uint8_t)v; }
- (void)setVertexBuffer:(id<MTLBuffer>)b offset:(NSUInteger)o atIndex:(NSUInteger)i { [_pass buffer:b offset:o slot:i stage:0]; }
- (void)setFragmentBuffer:(id<MTLBuffer>)b offset:(NSUInteger)o atIndex:(NSUInteger)i { [_pass buffer:b offset:o slot:i stage:1]; }
- (void)setVertexBytes:(const void *)p length:(NSUInteger)n atIndex:(NSUInteger)i { [_pass bytes:p length:n slot:i stage:0]; }
- (void)setFragmentBytes:(const void *)p length:(NSUInteger)n atIndex:(NSUInteger)i { [_pass bytes:p length:n slot:i stage:1]; }
- (void)setFragmentTexture:(id<MTLTexture>)t atIndex:(NSUInteger)i { [_pass texture:(id)t slot:i stage:1]; }
- (void)setFragmentSamplerState:(id<MTLSamplerState>)s atIndex:(NSUInteger)i { [_pass sampler:(id)s slot:i stage:1]; }
- (void)draw:(MTLPrimitiveType)type count:(NSUInteger)n instances:(NSUInteger)instances {
    xeRequire((type==MTLPrimitiveTypeTriangle || type==MTLPrimitiveTypeTriangleStrip) && n<=65536 && instances && instances<=UINT32_MAX);
    xeRequire(_pass.program.depth==_depth.depthWriteEnabled && _pass.program.stencil==(_depth.frontFaceStencil!=nil));
    _pass->bindings.strip=type==MTLPrimitiveTypeTriangleStrip;
    _pass->bindings.vertices=(unsigned)n;
    _pass->bindings.instances=(unsigned)instances;
    [_pass encode:64 slm:0];
}
- (void)drawPrimitives:(MTLPrimitiveType)t vertexStart:(NSUInteger)start vertexCount:(NSUInteger)n instanceCount:(NSUInteger)instances {
    xeRequire(start==0);
    _pass->bindings.index_type=NM_DIRECT;
    [self draw:t count:n instances:instances];
}
- (void)drawPrimitives:(MTLPrimitiveType)t vertexStart:(NSUInteger)start vertexCount:(NSUInteger)n {
    [self drawPrimitives:t vertexStart:start vertexCount:n instanceCount:1];
}
- (void)drawIndexedPrimitives:(MTLPrimitiveType)t indexCount:(NSUInteger)n indexType:(MTLIndexType)type indexBuffer:(id<MTLBuffer>)b
    indexBufferOffset:(NSUInteger)o instanceCount:(NSUInteger)instances {
    xeRequire(b && o<b.length && type<=MTLIndexTypeUInt32);
    [_pass.reads addObject:b];
    _pass->bindings.indices=(nm_range){b.gpuAddress+o,b.length-o};
    _pass->bindings.index_type=type==MTLIndexTypeUInt16 ? NM_U16:NM_U32;
    [self draw:t count:n instances:instances];
}
- (void)drawIndexedPrimitives:(MTLPrimitiveType)t indexCount:(NSUInteger)n indexType:(MTLIndexType)type indexBuffer:(id<MTLBuffer>)b indexBufferOffset:(NSUInteger)o {
    [self drawIndexedPrimitives:t indexCount:n indexType:type indexBuffer:b indexBufferOffset:o instanceCount:1];
}
@end
