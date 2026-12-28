// SPDX-License-Identifier: MIT
@interface XeMTLRenderCommandEncoder : XeEncoder
@property BOOL multisample;
@property XeMTLTexture *target, *second, *third, *fourth, *depth, *stencil;
@end
@implementation XeMTLRenderCommandEncoder {
    XeMTLRenderPipelineState *_state;
    XeMTLTexture *_planes[2], *_source, *_background, *_sdf;
    NSData *_glassUniforms, *_opacity;
    XeMTLSamplerState *_sampler;
    NSData *_vertex, *_clip, *_mip;
    XeMTLBuffer *_vb[2], *_ib[2];
    NSUInteger _vo[2], _io[2];
    XeMTLDepthStencilState *_depthState;
    XeDraw _draw;
    XeMTLRenderCommandEncoder *_producer;
    XeFence *_update;
    XeMTLBuffer *_indirect;
    NSUInteger _argumentOffset;
    unsigned _passes, _ref;
}
- (instancetype)init {
    if ((self = [super init])) _draw.width = _draw.height = 256;
    return self;
}
- (void)setCullMode:(MTLCullMode)mode {
    if (![self canEncode] || _draw.count || mode>MTLCullModeBack) self.cb.invalid=YES;
    else _draw.cull=(unsigned)mode;
}
- (void)setFrontFacingWinding:(MTLWinding)winding {
    if (![self canEncode] || _draw.count || winding>MTLWindingCounterClockwise) self.cb.invalid=YES;
    else _draw.winding=(unsigned)winding;
}
- (void)updateFence:(id<MTLFence>)f afterStages:(MTLRenderStages)stages {
    if (!self.cb.active || !self.cb.operation || _update || self.cb.producer ||
        ![f isMemberOfClass:XeFence.class] || f.device!=(id)self.cb.queue.owner ||
        stages!=MTLRenderStageFragment || !_state || !_state->_program || _state->_program->sampled ||
        _target.format!=MTLPixelFormatBGRA8Unorm || !_target.iosurface ||
        !(_target.usage & MTLTextureUsageShaderRead) || _stencil || _multisample || _second)
        self.cb.invalid=YES;
    else _update=(id)f;
}
- (void)waitForFence:(id<MTLFence>)f beforeStages:(MTLRenderStages)stages {
    if (![self canEncode] || !self.cb.producer || _producer || self.cb.fence!=(id)f ||
        stages!=MTLRenderStageFragment) self.cb.invalid=YES;
    else _producer=self.cb.producer;
}
- (void)setScissorRect:(MTLScissorRect)r {
    if (![self canEncode] || _draw.count || !r.width || !r.height || r.x >= 256 || r.y >= 256 ||
        r.width > 256 - r.x || r.height > 256 - r.y) {
        self.cb.invalid = YES;
        return;
    }
    _draw.x = (unsigned)r.x;
    _draw.y = (unsigned)r.y;
    _draw.width = (unsigned)r.width;
    _draw.height = (unsigned)r.height;
}
- (void)setStencilReferenceValue:(uint32_t)value {
    if (![self canEncode] || !_stencil || value > 255) self.cb.invalid = YES;
    else _ref = value;
}
- (void)setDepthStencilState:(id<MTLDepthStencilState>)s {
    if ([self canEncode] && !_draw.count && [s isMemberOfClass:XeMTLDepthStencilState.class])
        _depthState = (XeMTLDepthStencilState *)s;
    else
        self.cb.invalid = YES;
}
- (void)setFragmentBuffer:(id<MTLBuffer>)b offset:(NSUInteger)o atIndex:(NSUInteger)i {
    if (!_bound) self.cb.invalid=YES;
    else [self bindBuffer:b offset:o slot:i stage:1];
}
- (void)setVertexTexture:(id<MTLTexture>)t atIndex:(NSUInteger)i {
    [self bindTexture:t slot:i stage:0];
}
- (void)setVertexSamplerState:(id<MTLSamplerState>)s atIndex:(NSUInteger)i {
    [self bindSampler:s slot:i stage:0];
}
- (void)setVertexBuffer:(id<MTLBuffer>)b offset:(NSUInteger)o atIndex:(NSUInteger)i {
    if (_bound) return [self bindBuffer:b offset:o slot:i stage:0];
    if (![self canEncode] || _draw.count || i > 1 || ![b isMemberOfClass:XeMTLBuffer.class] || o % 4 ||
        o > b.length || b.length - o < (i ? 64 : 96)) {
        self.cb.invalid = YES;
        return;
    }
    _vb[i] = (XeMTLBuffer *)b;
    _vo[i] = o;
}
- (void)drawIndexedPrimitives:(MTLPrimitiveType)t
                   indexCount:(NSUInteger)n
                    indexType:(MTLIndexType)type
                  indexBuffer:(id<MTLBuffer>)b
            indexBufferOffset:(NSUInteger)o
                instanceCount:(NSUInteger)instances {
    unsigned width = type == MTLIndexTypeUInt16 ? 2 : 4;
    if (![self canEncode] || !_state || !_state->_program || !_state->_mrt || !_second || _second.format!=MTLPixelFormatBGRA8Unorm || !_depthState || _depthState.stencil ||
        _background || _sdf || _glassUniforms || _opacity ||
        _source || _sampler || _vb[0] || _vb[1] || _vertex || _clip || _mip || _draw.count >= 2 ||
        t != MTLPrimitiveTypeTriangle || type > MTLIndexTypeUInt32 || !n || n > 4096 / width || !instances ||
        instances > 65536 || ![b isMemberOfClass:XeMTLBuffer.class] || o % width || o > b.length ||
        n * width > b.length - o) {
        self.cb.invalid = YES;
        return;
    }
    unsigned i = _draw.count++;
    _ib[i] = (XeMTLBuffer *)b;
    _io[i] = o;
    _draw.draws[i] = (XeIndexed){NULL, (unsigned)n, width, (unsigned)instances};
}
- (void)setVertexBytes:(const void *)bytes length:(NSUInteger)n atIndex:(NSUInteger)i {
    if (_bound) return [self bindBytes:bytes length:n slot:i stage:0];
    if ([self canEncode] && !_draw.count && !i && n == 32 && bytes)
        _vertex = [NSData dataWithBytes:bytes length:n];
    else
        self.cb.invalid = YES;
}
- (void)setFragmentBytes:(const void *)bytes length:(NSUInteger)n atIndex:(NSUInteger)i {
    if (_bound) return [self bindBytes:bytes length:n slot:i stage:1];
    if ([self canEncode] && !_draw.count && i == 1 && (n == 224 || n == 272) && bytes)
        _glassUniforms = [NSData dataWithBytes:bytes length:n];
    else if ([self canEncode] && !_draw.count && i == 6 && n == 2 && bytes)
        _opacity = [NSData dataWithBytes:bytes length:n];
    else if ([self canEncode] && !_draw.count && !i && n == 4 && bytes && !memcmp(bytes, &(uint32_t){0}, 4))
        _mip = [NSData dataWithBytes:bytes length:n];
    else if ([self canEncode] && !_draw.count && i == 1 && n == 16 && bytes)
        _clip = [NSData dataWithBytes:bytes length:n];
    else
        self.cb.invalid = YES;
}
- (void)setFragmentTexture:(id<MTLTexture>)t atIndex:(NSUInteger)i {
    if (_bound) return [self bindTexture:t slot:i stage:1];
    if ([self canEncode] && !_draw.count && i<2 && [t isMemberOfClass:XeMTLTexture.class] &&
        ((XeMTLTexture *)t).video && t.iosurfacePlane==i) {
        _planes[i]=(XeMTLTexture *)t;
    } else if ([self canEncode] && !_draw.count && (i == 3 || i == 4) &&
        [t isMemberOfClass:XeMTLTexture.class] && t.width == 256 && ((XeMTLTexture *)t).rgba &&
        t.pixelFormat == (i == 3 ? MTLPixelFormatRGBA8Unorm : MTLPixelFormatRGBA16Float)) {
        if (i == 3) _background = (XeMTLTexture *)t;
        else _sdf = (XeMTLTexture *)t;
    } else if ([self canEncode] && !_draw.count && !i && [t isMemberOfClass:XeMTLTexture.class] &&
        ((t== (id)_producer.target && (t.usage & MTLTextureUsageShaderRead)) || ((XeMTLTexture *)t).rgba || ((XeMTLTexture *)t).layers || t.arrayLength==4))
        _source = (XeMTLTexture *)t;
    else
        self.cb.invalid = YES;
}
- (void)setFragmentSamplerState:(id<MTLSamplerState>)s atIndex:(NSUInteger)i {
    if (_bound) return [self bindSampler:s slot:i stage:1];
    if ([self canEncode] && !_draw.count && !i && [s isMemberOfClass:XeMTLSamplerState.class] &&
        !((XeMTLSamplerState *)s).reflectedOnly)
        _sampler = (XeMTLSamplerState *)s;
    else
        self.cb.invalid = YES;
}
- (void)setRenderPipelineState:(id<MTLRenderPipelineState>)p {
    if ([self canEncode] && !_draw.count && [p isMemberOfClass:XeMTLRenderPipelineState.class])
        {
        _state = (XeMTLRenderPipelineState *)p;
        if (!_state->_generic && (_third || !!_second!=!!_depth)) self.cb.invalid=YES;
        _bound = _state->_generic ? [XeReflectedBindings new] : nil;
    }
    else
        self.cb.invalid = YES;
}
- (void)drawPrimitives:(MTLPrimitiveType)type indirectBuffer:(id<MTLBuffer>)b indirectBufferOffset:(NSUInteger)o {
    if (![b isMemberOfClass:XeMTLBuffer.class] || o%4 || o>b.length || b.length-o<16 ||
        !_state || !_state->_array || _state->_layers) { self.cb.invalid=YES; return; }
    _indirect=(id)b;
    _argumentOffset=o;
    [self drawPrimitives:type vertexStart:0 vertexCount:4];
}
- (void)drawPrimitives:(MTLPrimitiveType)type vertexStart:(NSUInteger)first vertexCount:(NSUInteger)n {
    if (_bound) {
        if (![self canEncode] || first || n<3 || n>UINT32_MAX || _multisample || _stencil ||
            _draw.winding || _state->_format!=_target.format || _state->_formats[1]!=_second.format ||
            _state->_formats[2]!=_third.format || _state->_formats[3]!=_fourth.format ||
            _state->_generic->reflection.depth!=!!_depth || !!_depth!=!!_depthState || _depthState.stencil ||
            (type!=MTLPrimitiveTypeTriangle && type!=MTLPrimitiveTypeTriangleStrip)) {
            self.cb.invalid=YES; return;
        }
        _bound->color[0]=_target; _bound->color[1]=_second; _bound->depth=_depth;
        _bound->color[2]=_third; _bound->color[3]=_fourth;
        nm_bindings *b=&_bound->bindings;
        b->viewport=(nm_rect){0,0,256,256};
        b->scissor=(nm_rect){_draw.x,_draw.y,_draw.width,_draw.height};
        b->vertices=(unsigned)n; b->strip=type==MTLPrimitiveTypeTriangleStrip;
        b->independent_blend=true;
        memcpy(b->targets,_state->_targets,sizeof(b->targets)); b->cull=_draw.cull;
        self.cb.operation=^BOOL(const XeTransport *tr) {
            return [self->_bound execute:self->_state->_generic transport:tr];
        };
        return;
    }
    if ((_state && _state->_video) || _planes[0] || _planes[1]) {
        XeMTLTexture *y=_planes[0], *uv=_planes[1];
        if (![self canEncode] || !_state || !_state->_program || !_state->_video ||
            !y.video || y.video!=uv.video || y.backing!=uv.backing ||
            y.planeOffset+y.pitch*256>uv.planeOffset || _state->_format!=_target.format ||
            !_target.iosurface || _second || _depthState || _multisample || _stencil ||
            !_sampler || _sampler.linearMip || _source || _vertex || _clip || _mip ||
            _vb[0] || _vb[1] || _background || _sdf || _glassUniforms || _opacity ||
            self.cb.producer || first || n!=3 || type!=MTLPrimitiveTypeTriangle ||
            _draw.cull || _draw.winding || _draw.width!=256 || _draw.height!=256) {
            self.cb.invalid=YES; return;
        }
        _draw.video=y.video;
        _draw.videoBytes=(unsigned)IOSurfaceGetAllocSize(y.iosurface);
        for (unsigned i=0;i<2;i++) {
            _draw.pitch[i]=(unsigned)_planes[i].pitch;
            _draw.offset[i]=(unsigned)_planes[i].planeOffset;
        }
        [self record];
        return;
    }
    if (self.cb.producer || (_state && _state->_graph)) {
        if (![self canEncode] || !_producer || !_state || !_state->_graph || !_state->_program ||
            _source!=_producer.target || !_sampler || _sampler.linearMip || _target.format!=_state->_format ||
            !_target.iosurface || _second || _stencil || _multisample || _depthState || _vertex || _clip ||
            _mip || _vb[0] || _vb[1] || _background || _sdf || _glassUniforms || _opacity ||
            first || n!=3 || type!=MTLPrimitiveTypeTriangle || _draw.cull || _draw.winding ||
            _draw.width!=256 || _draw.height!=256) { self.cb.invalid=YES; return; }
        self.cb.producer=nil;
        [self record];
        return;
    }
    BOOL glass = _state && _state->_program && _state->_program->dual_texture;
    if (_multisample || glass) {
        if (![self canEncode] || !_state || !_state->_program || _state->_program->multisample != _multisample ||
            _target.format != _state->_format || _second || _stencil || _depthState || first ||
            _draw.width != 256 || _draw.height != 256 || _source || _sampler || _vb[0] || _vb[1] ||
            _vertex || _clip || _mip || glass != !!_background || (glass && !_state->_analytic) != !!_sdf ||
            (glass && _glassUniforms.length!=(_state->_analytic ? 272u : 224u)) ||
            glass != !!_glassUniforms || glass != !!_opacity ||
            (glass ? (type != MTLPrimitiveTypeTriangleStrip || n != 4) :
                     (type != MTLPrimitiveTypeTriangle || n != 3))) {
            self.cb.invalid = YES;
            return;
        }
        [self record];
        return;
    }
    if (_background || _sdf || _glassUniforms || _opacity ||
        (_state && _state->_program && _state->_program->multisample)) {
        self.cb.invalid = YES;
        return;
    }
    if (_stencil) {
        if (![self canEncode] || !_state || !_state->_program || !_state->_stencil || !_depthState.stencil ||
            _passes >= 2 || _depthState.replace != !_passes || _state->_maskWrite != !_passes ||
            type != MTLPrimitiveTypeTriangleStrip || n != 4 || first != 4*_passes ||
            _draw.width != 256 || _draw.height != 256 || _source || _sampler || _vb[0] || _vb[1] ||
            _vertex || _clip || _mip) { self.cb.invalid = YES; return; }
        _draw.reference[_passes++] = _ref;
        if (_passes == 2) [self record];
        return;
    }
    if (![self canEncode] || !_state || !_state->_program || _state->_stencil || _state->_mrt || _second || _depthState ||
        _state->_format != _target.format || first ||
        _state->_layers!=_source.layers || (_state->_array != (_source.layers || _source.arrayLength==4)) ||
        ((_state->_array || _state->_hdr || _state->_quartz) ?
          (type != MTLPrimitiveTypeTriangleStrip || n != 4 || _draw.width != 256 || _draw.height != 256) :
          (type != MTLPrimitiveTypeTriangle || n != 3)) ||
        (_source && (_source.width != (_state->_hdr || _state->_layers ? 64 : _state->_quartz ? 256 : 128) ||
                     _source.format != (_state->_array ? MTLPixelFormatBGRA8Unorm : _state->_hdr ? MTLPixelFormatRGBA16Float : MTLPixelFormatRGBA8Unorm))) ||
        _state->_hdr != _sampler.linearMip || _state->_quartz != !!_mip ||
        _state->_program->sampled != !!_source || (!!_source && !_state->_quartz) != !!_sampler || _state->_uniforms != !!_vertex ||
        !!_vertex != !!_clip || _state->_sky != !!_vb[0] || !!_vb[0] != !!_vb[1]) {
        self.cb.invalid = YES;
        return;
    }
    [self record];
}
- (void)record {
    self.cb.operation = ^BOOL(const XeTransport *transport) {
        XeDraw d = self->_draw;
        d.stencil = self.stencil.z.mutableBytes;
        d.resolve = self->_state->_resolve;
        d.texture = (self->_background ?: self->_source).rgba.bytes;
        if (d.video) d.texture=IOSurfaceGetBaseAddress(self->_planes[0].iosurface);
        if (self->_state->_array) {
            d.array=true; d.layers=self->_state->_layers;
            d.texture=self->_source.linear;
            if (self->_indirect) d.indirect=(uint8_t *)self->_indirect.contents+self->_argumentOffset;
        }
        if (self->_producer) {
            d=self->_producer->_draw;
            d.producer=self->_producer->_state->_program;
            d.texture=IOSurfaceGetBaseAddress(self->_source.iosurface);
        }
        d.analytic=self->_state->_analytic;
        d.sdf = self->_sdf.rgba.bytes;
        d.glassUniforms = self->_glassUniforms.bytes;
        d.opacity = self->_opacity.bytes;
        d.sky = self->_state->_sky;
        d.hdr = self->_state->_hdr;
        d.quartz = self->_state->_quartz;
        d.vertex = d.sky ? (uint8_t *)self->_vb[0].contents + self->_vo[0] : self->_vertex.bytes;
        d.uniform = d.sky ? (uint8_t *)self->_vb[1].contents + self->_vo[1] : self->_clip.bytes;
        if (d.count) {
            d.second = IOSurfaceGetBaseAddress(self.second.iosurface);
            d.depth = self.depth.z.mutableBytes;
            for (unsigned i = 0; i < d.count; i++)
                d.draws[i].indices = (uint8_t *)self->_ib[i].contents + self->_io[i];
        }
        return transport->render &&
               transport->render(self->_state->_program, self.target.linear ?: IOSurfaceGetBaseAddress(self.target.iosurface),
                                 self.target.format == MTLPixelFormatRGB10A2Unorm, &d);
    };
}
- (void)endEncoding {
    if (_draw.count) [self record];
    XeMTLCommandBuffer *cb=self.cb;
    [super endEncoding];
    if (_update) {
        cb.fence=_update;
        cb.producer=self;
        cb.operation=nil;
    }
}
@end
