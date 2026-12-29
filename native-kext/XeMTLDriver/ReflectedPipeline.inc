// SPDX-License-Identifier: MIT
static BOOL reflectedFactor(MTLBlendFactor f,enum nm_factor *out) {
    static const enum nm_factor factors[]={
        NM_ZERO,NM_ONE,NM_SRC_COLOR,NM_INV_SRC_COLOR,NM_SRC_ALPHA,NM_INV_SRC_ALPHA,
        NM_DST_COLOR,NM_INV_DST_COLOR,NM_DST_ALPHA,NM_INV_DST_ALPHA
    };
    if (f>MTLBlendFactorOneMinusDestinationAlpha) return NO;
    *out=factors[f];
    return YES;
}

static BOOL reflectedBlend(MTLRenderPipelineColorAttachmentDescriptor *a,nm_blend *out) {
    *out=(nm_blend){a.blendingEnabled,NM_ONE,NM_ZERO,NM_ADD};
    if (!a.blendingEnabled) return YES;
    // Gen125 encoder exposes a single equation per attachment.
    if (a.sourceRGBBlendFactor!=a.sourceAlphaBlendFactor ||
        a.destinationRGBBlendFactor!=a.destinationAlphaBlendFactor ||
        a.rgbBlendOperation!=a.alphaBlendOperation || a.rgbBlendOperation>MTLBlendOperationMax)
        return NO;
    out->op=(unsigned)a.rgbBlendOperation;
    return reflectedFactor(a.sourceRGBBlendFactor,&out->src) &&
           reflectedFactor(a.destinationRGBBlendFactor,&out->dst);
}


static id xeVertexLayout(MTLRenderPipelineDescriptor *d,nm_vertex_layout attrs[16]) {
    for (unsigned i=16;i<31;i++) if (d.vertexDescriptor.attributes[i].format) return nil;
    for (unsigned i=0;i<16;i++) {
        MTLVertexAttributeDescriptor *attr=d.vertexDescriptor.attributes[i];
        if (!attr.format) continue;
        if (attr.bufferIndex>=31 || attr.offset>2047) return nil;
        MTLVertexBufferLayoutDescriptor *layout=d.vertexDescriptor.layouts[attr.bufferIndex];
        if (layout.stepFunction!=MTLVertexStepFunctionPerVertex || layout.stepRate!=1 ||
            layout.stride>2048) return nil;
        nm_vertex_layout v={(unsigned)attr.bufferIndex,(unsigned)attr.offset,(unsigned)layout.stride,4,NM_FLOAT};
        switch (attr.format) {
        case MTLVertexFormatUChar4Normalized: v.format=NM_UNORM8; break;
        case MTLVertexFormatHalf2: v.format=NM_HALF; v.components=2; break;
        case MTLVertexFormatHalf4: v.format=NM_HALF; break;
        case MTLVertexFormatInt4: v.format=NM_INT4; break;
        case MTLVertexFormatUInt4: v.format=NM_UINT4; break;
        default:
            if (attr.format<MTLVertexFormatFloat || attr.format>MTLVertexFormatFloat4) return nil;
            v.components=(unsigned)(attr.format-MTLVertexFormatFloat+1);
        }
        attrs[i]=v;
    }
    return d;
}
