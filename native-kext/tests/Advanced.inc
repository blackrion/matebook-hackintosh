// SPDX-License-Identifier: MIT
static int finish(id<MTLDevice> d, id<MTLCommandBuffer> cb, BOOL live) {
    id<MTLSharedEvent> event = [d newSharedEvent];
    event.signaledValue = 3;
    CHECK(event.signaledValue == 3 && ![event waitUntilSignaledValue:9 timeoutMS:0]);
    [cb encodeSignalEvent:event value:9];
    __block unsigned calls = 0;
    __block BOOL success = NO;
    __weak id<MTLCommandBuffer> expected = cb;
    [cb addCompletedHandler:^(id<MTLCommandBuffer> done) {
        calls++;
        success = done == expected &&
                  done.status == (live ? MTLCommandBufferStatusCompleted : MTLCommandBufferStatusError) &&
                  event.signaledValue == (live ? 9 : 3) && !NSThread.isMainThread;
    }];
    [cb commit];
    if (live) [cb commit]; // live replay guard, offline misuse is tested separately
    [cb waitUntilCompleted];
    CHECK(calls == 1 && success && [event waitUntilSignaledValue:9 timeoutMS:0] == live);
    printf("async completion=%u event=%llu\n", calls, event.signaledValue);
    return 0;
}

static id<MTLTexture> surfaceTarget(id<MTLDevice> d, MTLTextureUsage usage) {
    NSDictionary *props = @{
        (id)kIOSurfaceWidth : @256,
        (id)kIOSurfaceHeight : @256,
        (id)kIOSurfaceBytesPerElement : @4,
        (id)kIOSurfaceBytesPerRow : @1024,
        (id)kIOSurfacePixelFormat : @0x42475241
    };
    id owner = CFBridgingRelease(IOSurfaceCreate((__bridge CFDictionaryRef)props));
    IOSurfaceRef s = (__bridge IOSurfaceRef)owner;
    if (!s || IOSurfaceLock(s, 0, NULL)) return nil;
    uint32_t *pixels = IOSurfaceGetBaseAddress(s);
    for (unsigned i = 0; i < 65536; i++)
        pixels[i] = 0xdeadbeef;
    if (IOSurfaceUnlock(s, 0, NULL)) return nil;
    MTLTextureDescriptor *desc =
        [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                                           width:256
                                                          height:256
                                                       mipmapped:NO];
    desc.storageMode = MTLStorageModeShared;
    desc.usage = usage;
    return [d newTextureWithDescriptor:desc iosurface:s plane:0];
}

static int advancedCompute(id<MTLDevice> d, id<MTLCommandQueue> q, BOOL live, BOOL image) {
    NSString *name = image ? @"write_2d" : @"slm_reduce";
    id<MTLFunction> f = [library(d, name) newFunctionWithName:name];
    id<MTLComputePipelineState> p = [d newComputePipelineStateWithFunction:f error:NULL];
    CHECK(p && p.staticThreadgroupMemoryLength == (image ? 0 : 256));
    id<MTLCommandBuffer> cb = [q commandBuffer];
    id<MTLComputeCommandEncoder> e = [cb computeCommandEncoder];
    [e setComputePipelineState:p];
    id<MTLTexture> t = nil;
    id<MTLBuffer> out = nil;
    float sums[64] = {};
    if (image) {
        t = surfaceTarget(d, MTLTextureUsageShaderWrite);
        CHECK(t);
        [e setTexture:t atIndex:0];
        [e dispatchThreadgroups:MTLSizeMake(8, 256, 1) threadsPerThreadgroup:MTLSizeMake(32, 1, 1)];
    } else {
        id<MTLBuffer> in = [d newBufferWithLength:16384 options:0];
        out = [d newBufferWithLength:256 options:0];
        CHECK(in && out);
        float *a = in.contents;
        for (unsigned i = 0; i < 4096; i++) {
            a[i] = ((int)((i * 4051 + 29) % 8191) - 4095) / 16.f;
            sums[i / 64] += a[i];
        }
        [e setThreadgroupMemoryLength:256 atIndex:0];
        [e setBuffer:in offset:0 atIndex:0];
        [e setBuffer:out offset:0 atIndex:2];
        [e dispatchThreadgroups:MTLSizeMake(64, 1, 1) threadsPerThreadgroup:MTLSizeMake(64, 1, 1)];
    }
    [e endEncoding];
    CHECK(!finish(d, cb, live));
    if (!live) return 0;
    if (image) {
        CHECK(!IOSurfaceLock(t.iosurface, kIOSurfaceLockReadOnly, NULL));
        const uint32_t *v = IOSurfaceGetBaseAddress(t.iosurface);
        for (unsigned y = 0; y < 256; y++)
            for (unsigned x = 0; x < 256; x++)
                CHECK(v[y * 256 + x] == (0xff000000u | (x << 16) | (y << 8) | (x ^ y)));
        CHECK(!IOSurfaceUnlock(t.iosurface, kIOSurfaceLockReadOnly, NULL));
        puts("CCS0 storage texture 65536/65536");
    } else {
        float max = 0;
        for (unsigned i = 0; i < 64; i++) {
            float value = ((float *)out.contents)[i];
            CHECK(isfinite(value));
            max = fmaxf(max, fabsf(value - sums[i]));
        }
        printf("CCS0 SLM + barrier 64 groups max_err=%g\n", max);
        CHECK(!max);
        puts("SLM 64/64 exact");
    }
    return 0;
}

static int advancedRender(id<MTLDevice> d, id<MTLCommandQueue> q, BOOL live, BOOL sky, BOOL variant) {
    BOOL clip = sky && variant, single = !sky && variant;
    id<MTLLibrary> lib = library(
        d,
        sky ? @"/System/Library/PrivateFrameworks/SkyLight.framework/Resources/SkyLightShaders.air64.metallib"
            : @"primitives");
    CHECK(lib);
    MTLRenderPipelineDescriptor *pd = [MTLRenderPipelineDescriptor new];
    pd.vertexFunction = [lib newFunctionWithName:sky ? @"SimpleVertex" : @"primitives_vs"];
    pd.fragmentFunction = [lib newFunctionWithName:sky ? @"SimpleTextureFragment" : @"primitives_fs"];
    MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
    for (unsigned i = 0; i < (sky ? 1u : 2u); i++) {
        pd.colorAttachments[i].pixelFormat = MTLPixelFormatBGRA8Unorm;
        pass.colorAttachments[i].texture = surfaceTarget(d, MTLTextureUsageRenderTarget);
        CHECK(pass.colorAttachments[i].texture);
        pass.colorAttachments[i].loadAction = MTLLoadActionLoad;
        pass.colorAttachments[i].storeAction = MTLStoreActionStore;
    }
    if (sky) {
        MTLRenderPipelineColorAttachmentDescriptor *a = pd.colorAttachments[0];
        a.blendingEnabled = YES;
        a.sourceRGBBlendFactor = a.sourceAlphaBlendFactor = MTLBlendFactorSourceAlpha;
        a.destinationRGBBlendFactor = a.destinationAlphaBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
    } else {
        pd.depthAttachmentPixelFormat = MTLPixelFormatDepth32Float;
        MTLTextureDescriptor *z =
            [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatDepth32Float
                                                               width:256
                                                              height:256
                                                           mipmapped:NO];
        z.storageMode = MTLStorageModePrivate;
        z.usage = MTLTextureUsageRenderTarget;
        pass.depthAttachment.texture = [d newTextureWithDescriptor:z];
        pass.depthAttachment.loadAction = MTLLoadActionClear;
        pass.depthAttachment.clearDepth = 1;
        pass.depthAttachment.storeAction = MTLStoreActionStore;
    }
    NSError *error = nil;
    id<MTLRenderPipelineState> p = [d newRenderPipelineStateWithDescriptor:pd error:&error];
    if (error) NSLog(@"%@", error);
    CHECK(p);
    uint64_t start = now();
    CHECK(p == [d newRenderPipelineStateWithDescriptor:pd error:NULL]);
    printf("%s PSO memory hit %llu ns\n", sky ? "SkyLight" : "MRT", now() - start);
    id<MTLCommandBuffer> cb = [q commandBuffer];
    id<MTLRenderCommandEncoder> e = [cb renderCommandEncoderWithDescriptor:pass];
    CHECK(e);
    [e setRenderPipelineState:p];
    if (clip) [e setScissorRect:(MTLScissorRect){80, 110, 36, 27}];
    if (sky) {
        id<MTLBuffer> v = [d newBufferWithLength:112 options:0], m = [d newBufferWithLength:80 options:0];
        CHECK(v && m);
        float matrix[16] = {1, 0, 0, 0, 0, .5, 0, 0, 0, 0, 0, 0, -.5, -.25, .5, 1};
        memcpy((uint8_t *)m.contents + 16, matrix, sizeof(matrix));
        float *attr = (float *)v.contents + 4;
        attr[8] = attr[12] = attr[17] = 1;
        attr[21] = .5;
        [e setVertexBuffer:v offset:16 atIndex:0];
        [e setVertexBuffer:m offset:16 atIndex:1];
        MTLTextureDescriptor *src =
            [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                               width:128
                                                              height:128
                                                           mipmapped:NO];
        src.storageMode = MTLStorageModeShared;
        src.usage = MTLTextureUsageShaderRead;
        id<MTLTexture> t = [d newTextureWithDescriptor:src];
        uint32_t data[128 * 128];
        for (unsigned y = 0; y < 128; y++)
            for (unsigned x = 0; x < 128; x++)
                data[y * 128 + x] = 0xff000000u | x | (y << 8) | ((x ^ y) << 16);
        [t replaceRegion:MTLRegionMake2D(0, 0, 128, 128) mipmapLevel:0 withBytes:data bytesPerRow:512];
        [e setFragmentTexture:t atIndex:0];
        [e setFragmentSamplerState:[d newSamplerStateWithDescriptor:[MTLSamplerDescriptor new]] atIndex:0];
        [e drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    } else {
        MTLDepthStencilDescriptor *ds = [MTLDepthStencilDescriptor new];
        CHECK(![d newDepthStencilStateWithDescriptor:ds]);
        ds.depthCompareFunction = MTLCompareFunctionLess;
        ds.depthWriteEnabled = YES;
        id<MTLDepthStencilState> state = [d newDepthStencilStateWithDescriptor:ds];
        CHECK(state);
        [e setDepthStencilState:state];
        uint16_t nearIDs[] = {0, 1, 2, 2, 1, 3};
        // Change both the supplied indices and the instance count. This
        // distinguishes caller geometry from render_batch.h's example draws.
        if (single)
            for (unsigned i = 0; i < 6; i++)
                nearIDs[i] += 4;
        uint32_t farIDs[] = {4, 5, 6, 6, 5, 7};
        id<MTLBuffer> indices = [d newBufferWithLength:40 options:0];
        CHECK(indices);
        memcpy((uint8_t *)indices.contents + 4, nearIDs, 12);
        memcpy((uint8_t *)indices.contents + 16, farIDs, 24);
        [e drawIndexedPrimitives:MTLPrimitiveTypeTriangle
                      indexCount:6
                       indexType:MTLIndexTypeUInt16
                     indexBuffer:indices
               indexBufferOffset:4
                   instanceCount:single ? 1 : 2];
        if (!single)
            [e drawIndexedPrimitives:MTLPrimitiveTypeTriangle
                          indexCount:6
                           indexType:MTLIndexTypeUInt32
                         indexBuffer:indices
                   indexBufferOffset:16
                       instanceCount:2];
    }
    [e endEncoding];
    CHECK(!finish(d, cb, live));
    if (!live) return 0;
    for (unsigned i = 0; i < (sky ? 1u : 2u); i++) {
        IOSurfaceRef s = pass.colorAttachments[i].texture.iosurface;
        CHECK(!IOSurfaceLock(s, kIOSurfaceLockReadOnly, NULL));
        const uint32_t *pixels = IOSurfaceGetBaseAddress(s);
        unsigned bad = 0, inside = 0;
        for (int y = 0; y < 256; y++)
            for (int x = 0; x < 256; x++) {
                BOOL right = x >= 128, far = single || y < 64 || y >= 192;
                uint32_t expected = i ? 0xffff0000u | (!far * 0xff00u) | (!right * 255u)
                                      : 0xff000000u | (right * 0xff0000u) | (far * 0xff00u);
                if (single && right) expected = 0xdeadbeef;
                if (sky) {
                    int dx = 2 * x + 1 - 128, dy = 319 - 2 * y;
                    BOOL hit = dx > 0 && dy > 0 && dx + 2 * dy < 256 &&
                               (!clip || (x >= 80 && x < 116 && y >= 110 && y < 137));
                    unsigned u = x - 64, v = 159 - y;
                    expected = hit ? 0xff000000u | (u << 16) | (v << 8) | (u ^ v) : 0xdeadbeef;
                    inside += hit;
                }
                if (pixels[y * 256 + x] != expected && bad++ < 3)
                    fprintf(stderr, "(%d,%d) got %08x expected %08x\n", x, y, pixels[y * 256 + x], expected);
            }
        CHECK(!IOSurfaceUnlock(s, kIOSurfaceLockReadOnly, NULL));
        printf("%s RT%u %u/65536 inside=%u\n",
               sky      ? (clip ? "SkyLight scissor" : "SkyLight")
               : single ? "Single instance MRT"
                        : "Indexed instanced D32 LESS MRT",
               i, 65536 - bad, inside);
        CHECK(!bad && (!sky || inside == (clip ? 828u : 4096u)));
    }
    return 0;
}
