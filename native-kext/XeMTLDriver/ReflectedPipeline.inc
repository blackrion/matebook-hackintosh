// SPDX-License-Identifier: MIT
static id reflectedRender(MTLRenderPipelineDescriptor *d,XeMTLFunction *vs,
                          XeMTLFunction *fs,NSError **error) {
    MTLRenderPipelineColorAttachmentDescriptor *a=d.colorAttachments[0], *b=d.colorAttachments[1];
    BOOL depth=d.depthAttachmentPixelFormat==MTLPixelFormatDepth32Float;
    if (d.rasterSampleCount!=1 || d.stencilAttachmentPixelFormat ||
        (d.depthAttachmentPixelFormat && !depth) || a.pixelFormat!=MTLPixelFormatBGRA8Unorm ||
        a.writeMask!=MTLColorWriteMaskAll || (b.pixelFormat &&
        (b.pixelFormat!=MTLPixelFormatRGB10A2Unorm || b.blendingEnabled ||
         a.blendingEnabled || b.writeMask!=MTLColorWriteMaskAll)) ||
        fs->_air.color_count!=(b.pixelFormat ? 2u : 1u)) return nil;
    for (unsigned i=2;i<8;i++) if (d.colorAttachments[i].pixelFormat) return nil;
    if (a.blendingEnabled && (a.sourceRGBBlendFactor!=MTLBlendFactorSourceAlpha ||
        a.sourceAlphaBlendFactor!=MTLBlendFactorSourceAlpha ||
        a.destinationRGBBlendFactor!=MTLBlendFactorOneMinusSourceAlpha ||
        a.destinationAlphaBlendFactor!=MTLBlendFactorOneMinusSourceAlpha ||
        a.rgbBlendOperation || a.alphaBlendOperation)) return nil;
    nm_vertex_layout attrs[16]={0};
    for (unsigned i=0;i<16;i++) {
        MTLVertexAttributeDescriptor *attr=d.vertexDescriptor.attributes[i];
        if (!attr.format) continue;
        if (attr.format<MTLVertexFormatFloat || attr.format>MTLVertexFormatFloat4 ||
            attr.bufferIndex>=31 || attr.offset>2047) return nil;
        MTLVertexBufferLayoutDescriptor *layout=d.vertexDescriptor.layouts[attr.bufferIndex];
        if (layout.stepFunction!=MTLVertexStepFunctionPerVertex || layout.stepRate!=1 ||
            layout.stride>2048) return nil;
        attrs[i]=(nm_vertex_layout){(unsigned)attr.bufferIndex,(unsigned)attr.offset,
            (unsigned)layout.stride,(unsigned)(attr.format-MTLVertexFormatFloat+1),NM_FLOAT};
    }
    XeMTLRenderPipelineState *state=[XeMTLRenderPipelineState new];
    nm_pipeline *p=state->_generic=calloc(1,sizeof(*p));
    if (!p || nm_link(p,&vs->_air,&fs->_air,attrs,depth,false,32)!=NM_OK)
        return fail(error,MTLLibraryErrorDomain,MTLLibraryErrorCompileFailure,@"Unsupported reflected render pipeline");
    state->_format=a.pixelFormat;
    state->_secondFormat=b.pixelFormat;
    state->_blend=a.blendingEnabled;
    return state;
}
