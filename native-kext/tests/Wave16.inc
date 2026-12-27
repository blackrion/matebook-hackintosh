// SPDX-License-Identifier: MIT
// Reference coverage, inputs and AIR uniform ABI from native-metal/xe_submit.
static int simdgroup(id<MTLDevice> d, id<MTLCommandQueue> q, BOOL live, unsigned width) {
    id<MTLFunction> f = [library(d, @"simdgroup_ops") newFunctionWithName:@"simdgroup_ops"];
    id<MTLComputePipelineState> p = [d newComputePipelineStateWithFunction:f error:NULL];
    CHECK(p && p.threadExecutionWidth == width);
    id<MTLCommandBuffer> cb = [q commandBuffer];
    id<MTLComputeCommandEncoder> e = [cb computeCommandEncoder];
    [e setComputePipelineState:p];
    id<MTLBuffer> buffers[3];
    for (unsigned i=0; i<3; ++i) {
        buffers[i] = [d newBufferWithLength:16384 options:MTLResourceStorageModeShared];
        CHECK(buffers[i].contents);
        [e setBuffer:buffers[i] offset:0 atIndex:i];
    }
    float *a=buffers[0].contents, *b=buffers[1].contents, *out=buffers[2].contents;
    for (unsigned i=0; i<4096; ++i) {
        a[i]=(int)((i*4051+29)%8191)-4095;
        b[i]=(i%width)/32.f;
        out[i]=NAN;
    }
    [e dispatchThreadgroups:MTLSizeMake(64,1,1) threadsPerThreadgroup:MTLSizeMake(64,1,1)];
    [e endEncoding];
    [cb commit];
    [cb waitUntilCompleted];
    if (!live) { CHECK(cb.status == MTLCommandBufferStatusError && cb.error); return 0; }
    CHECK(cb.status == MTLCommandBufferStatusCompleted && !cb.error);
    for (unsigned i=0; i<4096; i+=width) {
        float sum=0;
        for (unsigned j=0; j<width; ++j) sum+=a[i+j];
        for (unsigned j=0; j<width; ++j) CHECK(out[i+j]==sum+(j^13)/32.f);
    }
    printf("CCS0 simdgroup SIMD%u 4096/4096 max_err=0\n",width);
    return 0;
}

enum { SIDE=256 };
static bool coverage(const uint32_t *pixels) {
    const unsigned dx[] = {3,7,1,5}, dy[] = {1,3,5,7};
    unsigned count[5] = {0}, errors = 0;
    for (int y=0; y<SIDE; y++) for (int x=0; x<SIDE; x++) {
        unsigned hits=0;
        // Screen vertices (32,32), (208,32), (32,160). Work in eighths.
        if (x>=32 && y>=32) for (unsigned s=0; s<4; s++)
            hits += 8*(8*(x-32)+dx[s]) + 11*(8*(y-32)+dy[s]) < 8*8*176;
        uint32_t got = pixels[y*SIDE+x];
        uint32_t want = 0xff000000u | ((255*hits+2)/4)*0x010101u;
        if (got == want) count[hits]++;
        else if (errors++ < 6) fprintf(stderr,"(%d,%d) %08x expected %08x\n",x,y,got,want);
    }
    printf("MSAA4x exact=%u/65536 coverage 0/25/50/75/100%%=%u/%u/%u/%u/%u\n",
           SIDE*SIDE-errors,count[0],count[1],count[2],count[3],count[4]);
    return !errors && count[0] && count[1] && count[2] && count[3] && count[4];
}
// AIR air.struct_type_info, offsets in bytes. Unused effects stay at zero.
typedef struct {
    _Alignas(16) float displacement[4];
    float inner, inner_inv_height, outer, outer_inv_height;
    float thresholds[2], blur_radius, bleed_radius, bleed, bleed_inv_height;
    float shadow, shadow_inv_height, shadow_offset[2], shadow_radius, shadow_inv_radius;
    _Float16 color_matrix[3][3][4];
    float shadow_contribution, shadow_face_opacity;
    _Float16 blur_alpha[4], blur_dist[4], bleed_dist[2], bleed_opacity, face_opacity;
    _Float16 darken[2], shadow_offset_dist, shadow_opacity, refraction_opacity, holding_tone;
    _Float16 sdr_dist[2], clamp_limit, preserve_hue, sdr_white, workaround, complex_refraction;
} glass_uniforms;
_Static_assert(sizeof(glass_uniforms)==224 && offsetof(glass_uniforms,color_matrix)==80 &&
               offsetof(glass_uniforms,face_opacity)==182 && offsetof(glass_uniforms,complex_refraction)==208,
               "GlassBackgroundUniforms ABI");

static int edgeGlass(id<MTLDevice> d, id<MTLCommandQueue> q, BOOL live, BOOL glass, BOOL analytic) {
    id<MTLLibrary> lib = library(d, @"msaa4x");
    id<MTLLibrary> fs = glass ? library(d, @"/System/Library/Frameworks/QuartzCore.framework/Resources/default.metallib") : lib;
    MTLRenderPipelineDescriptor *pd = [MTLRenderPipelineDescriptor new];
    pd.vertexFunction = [lib newFunctionWithName:analytic ? @"sdf_vs" : glass ? @"glass_vs" : @"edge_vs"];
    pd.fragmentFunction = [fs newFunctionWithName:analytic ? @"glass_background_sdf_lph" : glass ? @"glass_background_no_bleed_lph" : @"edge_fs"];
    pd.colorAttachments[0].pixelFormat = MTLPixelFormatBGRA8Unorm;
    pd.rasterSampleCount = glass ? 4 : 1;
    CHECK(![d newRenderPipelineStateWithDescriptor:pd error:NULL]);
    pd.rasterSampleCount = glass ? 1 : 4;
    id<MTLRenderPipelineState> p = [d newRenderPipelineStateWithDescriptor:pd error:NULL];
    CHECK(p);
    uint64_t start=now();
    id<MTLRenderPipelineState> hot = [d newRenderPipelineStateWithDescriptor:pd error:NULL];
    uint64_t elapsed=now()-start;
    if (analytic) {
        CHECK(hot==p);
        uint64_t samples[9]={elapsed};
        for (unsigned i=1;i<9;i++) {
            start=now();
            hot=[d newRenderPipelineStateWithDescriptor:pd error:NULL];
            uint64_t ns=now()-start;
            CHECK(hot==p);
            unsigned j=i;
            while (j && samples[j-1]>ns) { samples[j]=samples[j-1]; --j; }
            samples[j]=ns;
        }
        printf("SDF hot PSO first=%llu ns median=%llu ns max=%llu ns\n",elapsed,samples[4],samples[8]);
        elapsed=samples[4];
    }
    NSUInteger size=[(id<XeISA>)p xeCode:MTLFunctionTypeFragment].length;
    printf("%s FS=%lu B memory hit=%llu ns\n",analytic?"glass_background_sdf_lph":glass?"glass_background_no_bleed_lph":"MSAA",size,elapsed);
    CHECK(hot==p && (!glass || (size==(analytic?64912u:30400u) && elapsed<50000)));
    NSDictionary *props = @{(id)kIOSurfaceWidth:@256, (id)kIOSurfaceHeight:@256,
        (id)kIOSurfaceBytesPerElement:@4, (id)kIOSurfaceBytesPerRow:@1024,
        (id)kIOSurfacePixelFormat:@(0x42475241)};
    id owner = CFBridgingRelease(IOSurfaceCreate((__bridge CFDictionaryRef)props));
    IOSurfaceRef s = (__bridge IOSurfaceRef)owner;
    CHECK(s && !IOSurfaceLock(s, 0, NULL));
    uint32_t *pixels = IOSurfaceGetBaseAddress(s);
    CHECK(pixels);
    for (int i = 0; i < 65536; i++) pixels[i] = 0xdeadbeef;
    CHECK(!IOSurfaceUnlock(s, 0, NULL));
    MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
        width:256 height:256 mipmapped:NO];
    td.storageMode = MTLStorageModeShared;
    td.usage = MTLTextureUsageRenderTarget;
    CHECK(![d newTextureWithDescriptor:td iosurface:s plane:1]);
    id<MTLTexture> texture = [d newTextureWithDescriptor:td iosurface:s plane:0];
    CHECK(texture.iosurface == s && texture.width == 256);
    MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
    pass.colorAttachments[0].texture = texture;
    pass.colorAttachments[0].loadAction = MTLLoadActionLoad;
    pass.colorAttachments[0].storeAction = MTLStoreActionStore;
    id<MTLTexture> bg=nil, sdf=nil;
    if (!glass) {
        CHECK([d supportsTextureSampleCount:4] && ![d supportsTextureSampleCount:2]);
        td.textureType=MTLTextureType2DMultisample;
        td.storageMode=MTLStorageModePrivate;
        td.sampleCount=2;
        CHECK(![d newTextureWithDescriptor:td]);
        td.sampleCount=4;
        id<MTLTexture> ms=[d newTextureWithDescriptor:td];
        CHECK(ms.sampleCount==4 && ms.textureType==MTLTextureType2DMultisample);
        pass.colorAttachments[0].texture=ms;
        pass.colorAttachments[0].loadAction=MTLLoadActionClear;
        pass.colorAttachments[0].clearColor=MTLClearColorMake(0,0,0,1);
        pass.colorAttachments[0].storeAction=MTLStoreActionMultisampleResolve;
        CHECK(![[q commandBuffer] renderCommandEncoderWithDescriptor:pass]);
        pass.colorAttachments[0].resolveTexture=ms;
        CHECK(![[q commandBuffer] renderCommandEncoderWithDescriptor:pass]);
        pass.colorAttachments[0].resolveTexture=texture;
        pass.colorAttachments[0].resolveLevel=1;
        CHECK(![[q commandBuffer] renderCommandEncoderWithDescriptor:pass]);
        pass.colorAttachments[0].resolveLevel=0;
    } else {
        td.usage=MTLTextureUsageShaderRead;
        td.pixelFormat=MTLPixelFormatRGBA8Unorm;
        bg=[d newTextureWithDescriptor:td];
        td.pixelFormat=MTLPixelFormatRGBA16Float;
        sdf=[d newTextureWithDescriptor:td];
        CHECK(bg && sdf && sdf.mipmapLevelCount==1);
    }
    glass_uniforms u = {
        .displacement={1,0,0,1}, .inner_inv_height=1, .outer_inv_height=1,
        .thresholds={0,1}, .blur_radius=1, .bleed_radius=1, .bleed_inv_height=1,
        .shadow_inv_height=1, .shadow_radius=1, .shadow_inv_radius=1,
        .blur_alpha={1,1,1,1}, .blur_dist={1,2,3,4}, .bleed_dist={0,1},
        .face_opacity=1, .refraction_opacity=1, .sdr_dist={0,1}, .clamp_limit=1, .sdr_white=1,
    };
    for (unsigned k=0;k<3;k++)
        for (unsigned j=0;j<3;j++) u.color_matrix[k][j][j]=1;
    _Float16 opacity=1;
    NSMutableData *inputs=[NSMutableData dataWithLength:65536*16];
    uint32_t *rgba=inputs.mutableBytes, *first=rgba+65536;
    _Float16 *field=(_Float16 *)(first+65536);
    for (unsigned step=0; step<(glass ? 3u : 1u); ++step) {
        id<MTLCommandBuffer> cb=[q commandBuffer];
        id<MTLRenderCommandEncoder> e=[cb renderCommandEncoderWithDescriptor:pass];
        CHECK(e);
        [e setRenderPipelineState:p];
        if (glass) {
            for (unsigned i=0; i<65536; ++i) {
                rgba[i]=0xff000000u | ((64+(i%256)/2)<<16) | ((64+i/512)<<8) | (step==2 ? 192 : 64);
                field[4*i]=-1;
                field[4*i+3]=1;
            }
            [bg replaceRegion:MTLRegionMake2D(0,0,256,256) mipmapLevel:0 withBytes:rgba bytesPerRow:1024];
            [sdf replaceRegion:MTLRegionMake2D(0,0,256,256) mipmapLevel:0 withBytes:field bytesPerRow:2048];
            [e setFragmentTexture:bg atIndex:3];
            if (analytic) {
                struct { float params[12]; glass_uniforms glass; } block={{2,2,0,0,1,0,0,1},u};
                [e setFragmentBytes:&block length:sizeof(block) atIndex:1];
            } else {
                [e setFragmentTexture:sdf atIndex:4];
                [e setFragmentBytes:&u length:sizeof(u) atIndex:1];
            }
            [e setFragmentBytes:&opacity length:sizeof(opacity) atIndex:6];
        }
        [e drawPrimitives:glass ? MTLPrimitiveTypeTriangleStrip : MTLPrimitiveTypeTriangle
              vertexStart:0 vertexCount:glass ? 4 : 3];
        [e endEncoding];
        [cb commit];
        [cb waitUntilCompleted];
        if (!live) { CHECK(cb.status==MTLCommandBufferStatusError && cb.error); return 0; }
        CHECK(cb.status==MTLCommandBufferStatusCompleted && !cb.error);
        CHECK(!IOSurfaceLock(s,kIOSurfaceLockReadOnly,NULL));
        if (glass) {
            unsigned exact=0, changed=0;
            for (unsigned i=0; i<65536; ++i) {
                uint32_t c=rgba[i];
                exact+=pixels[i]==((c&0xff00ff00u)|((c&255)<<16)|((c>>16)&255));
                if (!step) first[i]=pixels[i];
                changed+=pixels[i]!=first[i];
            }
            printf("Glass pass=%u exact=%u/65536 changed=%u\n",step,exact,changed);
            CHECK(exact==65536 && changed==(step==2 ? 65536u : 0u));
        } else CHECK(coverage(pixels));
        CHECK(!IOSurfaceUnlock(s,kIOSurfaceLockReadOnly,NULL));
    }
    return 0;
}
