// SPDX-License-Identifier: MIT
// The encoder owns the bound objects until the queue worker retires its fence.
// Read-only ranges are packed at execution time, after any event dependency.
@interface XeReflectedBindings : NSObject {
@public
    nm_bindings bindings;
    XeMTLTexture *color[4], *depth;
    XeMTLBuffer *buffers[3][31];
    NSData *constants[3][31];
    NSUInteger offsets[3][31];
    XeMTLTexture *textures[3][16];
    XeMTLSamplerState *samplers[3][16];
}
- (BOOL)execute:(const nm_pipeline *)p transport:(const XeTransport *)transport;
@end

static nm_range packInput(NSMutableData *arena,NSUInteger *cursor,const void *src,NSUInteger bytes) {
    NSUInteger start=(*cursor+4095)&~4095ull;
    if (!src || !bytes || start>XeRT || bytes>XeRT-start) return (nm_range){0};
    memcpy((uint8_t *)arena.mutableBytes+start,src,bytes);
    *cursor=start+bytes;
    return (nm_range){XeBase+start,bytes};
}

@implementation XeReflectedBindings
- (BOOL)execute:(const nm_pipeline *)p transport:(const XeTransport *)transport {
    if (!transport->generic) return NO;
    NSMutableData *arena=[NSMutableData dataWithLength:XeRT];
    NSUInteger cursor=XeData;
    XeBinding out[4]={0};
    unsigned count=0;
    const nm_pipeline_reflection *r=&p->reflection;
    if (r->depth) {
        if (depth.z.length!=XePlane) return NO;
        float *z=(float *)((uint8_t *)arena.mutableBytes+XeDepth);
        for (unsigned i=0;i<XePlane/4;i++) z[i]=1;
        bindings.depth=(nm_range){XeBase+XeDepth,XePlane};
        bindings.depth_test=bindings.depth_write=true;
        bindings.depth_compare=NM_LESS;
        cursor=XeDepth+XePlane;
    }
    for (unsigned s=r->compute ? 2:0;s<(r->compute ? 3u:2u);s++) {
        const nm_stage_layout *l=r->stages+s;
        nm_resources *res=bindings.stages+s;
        unsigned used=0;
        if (!s) for (unsigned i=0;i<16;i++)
            if (r->attribute_mask&(1u<<i)) used|=1u<<r->attributes[i].buffer;
        for (unsigned i=0;i<31;i++) {
            unsigned access=l->buffers[i].access;
            if (!access && !(used&(1u<<i))) continue;
            XeMTLBuffer *b=buffers[s][i];
            NSData *data=constants[s][i];
            NSUInteger o=offsets[s][i], n=data ? data.length : b.requested-o;
            if (access==NM_RW || access==NM_WRITE) {
                if (!r->compute || count || !b || b.capacity>XePlane) return NO;
                out[count++]=(XeBinding){b.pages,b.capacity,0};
                res->buffers[i]=(nm_range){XeBase+XeRT+o,n};
            } else {
                const void *src=data ? data.bytes : b ? (uint8_t *)b.pages+o : NULL;
                res->buffers[i]=packInput(arena,&cursor,src,n);
                if (!res->buffers[i].va) return NO;
            }
        }
        for (unsigned i=0;i<16;i++) {
            XeMTLSamplerState *sampler=samplers[s][i];
            if (sampler) {
                res->samplers[i]=sampler.linear ? NM_LINEAR : NM_NEAREST;
                res->sampler_state[i]=sampler.descriptor;
            }
            if (!l->textures[i].access) continue;
            XeMTLTexture *t=textures[s][i];
            if (!t || t.layers || t.multisample || t.video) return NO;
            unsigned side=(unsigned)t.side;
            if (l->textures[i].access==NM_READ) {
                BOOL shadow=t.format==MTLPixelFormatDepth32Float;
                if (!t.rgba || (!shadow && t.format!=MTLPixelFormatRGBA8Unorm)) return NO;
                nm_range range=packInput(arena,&cursor,t.rgba.bytes,t.rgba.length);
                res->textures[i]=(nm_image){range,side,side,side*4,shadow ? NM_R32F : NM_RGBA8,false,0,false};
            } else {
                if (count || !r->compute || !t.iosurface || !(t.usage&MTLTextureUsageShaderWrite) ||
                    t.format!=MTLPixelFormatBGRA8Unorm) return NO;
                out[count++]=(XeBinding){IOSurfaceGetBaseAddress(t.iosurface),XePlane,0};
                res->textures[i]=(nm_image){{XeBase+XeRT,XePlane},256,256,1024,NM_BGRA8,false,0,false};
            }
        }
    }
    for (unsigned i=0;i<r->colors;i++) {
        if (count>=4 || !color[i].iosurface) return NO;
        out[count++]=(XeBinding){IOSurfaceGetBaseAddress(color[i].iosurface),XePlane,0};
        BOOL ten=color[i].format==MTLPixelFormatRGB10A2Unorm;
        bindings.color_attachments[i]=(nm_image){{XeBase+XeRT+i*XePlane,XePlane},
            256,256,1024,ten ? NM_RGB10A2 : NM_BGRA8,ten,0,false};
    }
    // Describe exactly the command BO data region and the imported USERPTRs.
    // The VM is borrowed by nm_encode only for this synchronous submission.
    nm_va vm={0};
    nm_range range;
    if (nm_va_init(&vm,XeBase,XeRT+count*XePlane)) return NO;
    BOOL ok=nm_va_alloc(&vm,XeRT-XeData,4096,&range)==NM_OK;
    for (unsigned i=0;ok && i<count;i++)
        ok=nm_va_alloc(&vm,out[i].length,4096,&range)==NM_OK &&
           range.va==XeBase+XeRT+i*XePlane;
    nm_bindings job=bindings;
    job.vm=&vm;
    if (ok) ok=transport->generic(p,&job,arena.bytes,out,count,depth.z.mutableBytes);
    nm_va_destroy(&vm);
    return ok;
}
@end
