// SPDX-License-Identifier: MIT
static uint32_t pattern(unsigned i) { return 0x3f000000u + i*73; }
static uint32_t masked(unsigned i) {
    unsigned x=i%256,y=i/256;
    return x>=64 && x<192 && y>=64 && y<192 ? 0xffff00ffu : pattern(i);
}
static void transfer(id<MTLCommandBuffer> cb,id<MTLTexture> src,id<MTLTexture> dst) {
    id<MTLBlitCommandEncoder> e=[cb blitCommandEncoder];
    [e copyFromTexture:src sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0,0,0)
            sourceSize:MTLSizeMake(256,256,1) toTexture:dst destinationSlice:0 destinationLevel:0
            destinationOrigin:MTLOriginMake(0,0,0)];
    [e endEncoding];
}
static int relay(id<MTLDevice> d, BOOL live) {
    id<MTLCommandQueue> copy=[d newCommandQueue], renderQ=[d newCommandQueue], computeQ=[d newCommandQueue];
    id<MTLSharedEvent> event=[d newSharedEvent];
    id<MTLTexture> a=surfaceTarget(d,MTLTextureUsageRenderTarget), b=surfaceTarget(d,MTLTextureUsageRenderTarget);
    NSDictionary *props=@{(id)kIOSurfaceWidth:@256,(id)kIOSurfaceHeight:@256,
        (id)kIOSurfaceBytesPerElement:@4,(id)kIOSurfaceBytesPerRow:@1024,(id)kIOSurfacePixelFormat:@0};
    id owner=CFBridgingRelease(IOSurfaceCreate((__bridge CFDictionaryRef)props));
    MTLTextureDescriptor *td=[MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
        width:256 height:256 mipmapped:NO];
    td.storageMode=MTLStorageModeShared;
    td.usage=MTLTextureUsageUnknown;
    id<MTLTexture> tile=[d newTextureWithDescriptor:td iosurface:(__bridge IOSurfaceRef)owner plane:0];
    CHECK(a && b && tile && event && copy && renderQ && computeQ);
    uint32_t *in=IOSurfaceGetBaseAddress(a.iosurface), *raw=IOSurfaceGetBaseAddress(tile.iosurface);
    uint32_t *out=IOSurfaceGetBaseAddress(b.iosurface);
    CHECK(in && raw && out);
    for (unsigned i=0;i<65536;i++) in[i]=pattern(i);
    id<MTLCommandBuffer> invalid=[copy commandBuffer];
    transfer(invalid,a,a);
    [invalid commit]; [invalid waitUntilCompleted];
    CHECK(invalid.status==MTLCommandBufferStatusError);
    for (unsigned i=0;i<2;i++) {
        id<MTLCommandBuffer> cb=[copy commandBuffer];
        transfer(cb,i?tile:a,i?b:tile);
        [cb encodeSignalEvent:event value:i+1];
        [cb commit]; [cb waitUntilCompleted];
        CHECK(cb.status==(live?MTLCommandBufferStatusCompleted:MTLCommandBufferStatusError));
        if (!live) continue;
        CHECK(event.signaledValue==i+1);
        for (unsigned j=0;j<65536;j++) CHECK((i?out[j]:raw[tileIndex(j%256,j/256)])==pattern(j));
        printf("BCS0 %s 65536/65536 exact\n",i?"Tile4 -> Linear":"Linear -> Tile4");
    }
    // Replay the reverse transfer over poisoned output. Queue both
    // consumers first so neither can rely on host submission order.
    event=[d newSharedEvent];
    id<MTLCommandBuffer> producer=[copy commandBuffer];
    memset(out,0,262144);
    transfer(producer,tile,b);
    [producer encodeSignalEvent:event value:2];
    td.pixelFormat=MTLPixelFormatStencil8;
    td.storageMode=MTLStorageModePrivate;
    td.usage=MTLTextureUsageRenderTarget;
    id<MTLTexture> s=[d newTextureWithDescriptor:td];
    MTLRenderPassDescriptor *rp=[MTLRenderPassDescriptor renderPassDescriptor];
    rp.colorAttachments[0].texture=b;
    rp.colorAttachments[0].loadAction=MTLLoadActionLoad;
    rp.colorAttachments[0].storeAction=MTLStoreActionStore;
    rp.stencilAttachment.texture=s;
    rp.stencilAttachment.loadAction=MTLLoadActionClear;
    rp.stencilAttachment.storeAction=MTLStoreActionStore;
    id<MTLLibrary> lib=library(d,@"stencil_mask");
    id<MTLCommandBuffer> r=[renderQ commandBuffer];
    if (live) [r encodeWaitForEvent:event value:2];
    id<MTLRenderCommandEncoder> re=[r renderCommandEncoderWithDescriptor:rp];
    CHECK(s && lib && re);
    for (unsigned i=0;i<2;i++) {
        MTLRenderPipelineDescriptor *pd=[MTLRenderPipelineDescriptor new];
        pd.vertexFunction=[lib newFunctionWithName:@"mask_vs"];
        pd.fragmentFunction=[lib newFunctionWithName:@"mask_fs"];
        pd.colorAttachments[0].pixelFormat=b.pixelFormat;
        pd.colorAttachments[0].writeMask=i?MTLColorWriteMaskAll:MTLColorWriteMaskNone;
        pd.stencilAttachmentPixelFormat=s.pixelFormat;
        id<MTLRenderPipelineState> p=[d newRenderPipelineStateWithDescriptor:pd error:NULL];
        MTLDepthStencilDescriptor *ds=[MTLDepthStencilDescriptor new];
        MTLStencilDescriptor *f=[MTLStencilDescriptor new];
        f.stencilCompareFunction=i?MTLCompareFunctionEqual:MTLCompareFunctionAlways;
        f.depthStencilPassOperation=i?MTLStencilOperationKeep:MTLStencilOperationReplace;
        f.writeMask=i?0:255;
        ds.frontFaceStencil=ds.backFaceStencil=f;
        id<MTLDepthStencilState> state=[d newDepthStencilStateWithDescriptor:ds];
        CHECK(state && p);
        [re setRenderPipelineState:p];
        [re setDepthStencilState:state];
        [re setStencilReferenceValue:0x39];
        [re drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:i*4 vertexCount:4];
    }
    [re endEncoding];
    [r encodeSignalEvent:event value:3];
    id<MTLLibrary> mps=library(d,@"/System/Library/Frameworks/MetalPerformanceShaders.framework/Frameworks/MPSNeuralNetwork.framework/Resources/default.metallib");
    // A no-copy alias spanning both the masked and untouched parts of the RT.
    id<MTLBuffer> src=[d newBufferWithBytesNoCopy:out length:262144 options:0
        deallocator:^(void *ptr,NSUInteger size){ (void)ptr; (void)size; (void)b.iosurface; }];
    id<MTLBuffer> dst=[d newBufferWithLength:16384 options:0], count=[d newBufferWithLength:4 options:0];
    CHECK(mps && src.contents==out && dst && count);
    *(uint16_t *)count.contents=4096;
    for (unsigned i=0;i<2;i++) {
        NSString *name=i?@"batchNormSimpleBufferFillFloat":@"batchNormSimpleBufferCopy";
        id<MTLComputePipelineState> p=[d newComputePipelineStateWithFunction:[mps newFunctionWithName:name] error:NULL];
        CHECK(p);
        id<MTLCommandBuffer> cb=[computeQ commandBuffer];
        if (live) [cb encodeWaitForEvent:event value:3+i];
        id<MTLComputeCommandEncoder> e=[cb computeCommandEncoder];
        [e setComputePipelineState:p];
        [e setBuffer:dst offset:0 atIndex:0];
        [e setBuffer:src offset:65536 atIndex:1];
        [e setBuffer:count offset:0 atIndex:2];
        [e dispatchThreadgroups:MTLSizeMake(64,1,1) threadsPerThreadgroup:MTLSizeMake(64,1,1)];
        [e endEncoding];
        [cb encodeSignalEvent:event value:4+i];
        [cb commit];
        if (!i) {
            [r commit];
            [producer commit];
        }
        [cb waitUntilCompleted]; [r waitUntilCompleted]; [producer waitUntilCompleted];
        CHECK(producer.status==r.status);
        CHECK(r.status==(live?MTLCommandBufferStatusCompleted:MTLCommandBufferStatusError));
        CHECK(cb.status==r.status);
        if (!live) continue;
        CHECK(event.signaledValue==4+i);
        if (!i) {
            for (unsigned j=0;j<65536;j++) CHECK(out[j]==masked(j));
            // Supplement the Metal-visible mask check with the raw private
            // S8 snapshot. Only the test decodes its Tile4 sample addresses.
            NSData *plane=[(NSObject *)s valueForKey:@"z"];
            CHECK(plane.length==65536);
            for (unsigned y=0;y<256;y++) for (unsigned x=0;x<256;x++) {
                unsigned offset=4*tileIndex(x/4,y%32)+(y/32)*8192+x%4;
                CHECK(((const uint8_t *)plane.bytes)[offset]==(masked(y*256+x)==0xffff00ffu?0x39:0));
            }
            puts("RCS0 Tile4 S8 plane 65536/65536 exact");
            puts("RCS0 S8 REPLACE/EQUAL 65536/65536 exact");
        }
        for (unsigned j=0;j<4096;j++) CHECK(((uint32_t *)dst.contents)[j]==masked(16384+(i?0:j)));
        printf("CCS0 %s 4096/4096 bitwise max_err=0\n",name.UTF8String);
    }
    id<MTLBuffer> clone=[d newBufferWithLength:dst.length options:0];
    id<MTLCommandBuffer> cb=[copy commandBuffer];
    id<MTLBlitCommandEncoder> enc=[cb blitCommandEncoder];
    [enc copyFromBuffer:dst sourceOffset:0 toBuffer:clone destinationOffset:0 size:dst.length];
    [enc endEncoding];
    CHECK(!finish(d,cb,live));
    if (live) {
        CHECK(!memcmp(dst.contents,clone.contents,dst.length));
        puts("BCS0 buffer 16384 bytes exact, three queues event=5");
    }
    return 0;
}
