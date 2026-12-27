// SPDX-License-Identifier: MIT
static id<MTLFunction> variant(id<MTLLibrary> lib, NSString *name, bool alt) {
    MTLFunctionConstantValues *v=[MTLFunctionConstantValues new];
    float scale=alt ? 0.5f : [name isEqual:@"specialize"] ? 2.f : 1.f;
    unsigned mask=341;
    int bias=-7;
    if ([name isEqual:@"specialize"]) {
        [v setConstantValue:&mask type:MTLDataTypeUInt atIndex:27];
        if (alt) [v setConstantValue:&bias type:MTLDataTypeInt atIndex:9];
    }
    [v setConstantValue:&scale type:MTLDataTypeFloat atIndex:1];
    [v setConstantValue:&alt type:MTLDataTypeBool atIndex:0];
    id<MTLFunction> f=[lib newFunctionWithName:name constantValues:v error:NULL];
    [v reset];
    return f;
}
static int constants(id<MTLDevice>d,id<MTLCommandQueue>q,id<MTLHeap>h,BOOL live) {
    id<MTLLibrary> lib=library(d,@"func_const");
    CHECK(lib);
    MTLFunctionConstantValues *invalid=[MTLFunctionConstantValues new];
    unsigned wrong=1;
    [invalid setConstantValue:&wrong type:MTLDataTypeUInt atIndex:0];
    NSError *err=nil;
    CHECK(![lib newFunctionWithName:@"specialize" constantValues:invalid error:&err] && err);
    NSData *first=nil;
    for (unsigned alt=0;alt<2;++alt) @autoreleasepool {
        id<MTLFunction> f=variant(lib,@"specialize",alt);
        CHECK(f);
        id<MTLComputePipelineState> p=[d newComputePipelineStateWithFunction:f error:NULL];
        CHECK(p);
        NSData *hash=[(id<XeISA>)p xeHash:MTLFunctionTypeKernel];
        id<XeISA> hot=(id)[d newComputePipelineStateWithFunction:variant(lib,@"specialize",alt) error:NULL];
        CHECK(hash.length==32 && ![first isEqual:hash] && [[hot xeHash:MTLFunctionTypeKernel] isEqual:hash]);
        first=hash;
        printf("FC %u SHA256=",alt);
        for (unsigned i=0;i<32;++i) printf("%02x",((const uint8_t *)hash.bytes)[i]);
        puts("");
        id<MTLBuffer> b=h ? [h newBufferWithLength:262144 options:0] : [d newBufferWithLength:262144 options:0];
        CHECK(b && (!h || b.heap==h));
        memset(b.contents,0xff,262144);
        id<MTLCommandBuffer> cb=[q commandBuffer];
        id<MTLComputeCommandEncoder> e=[cb computeCommandEncoder];
        [e setComputePipelineState:p];
        [e setBuffer:b offset:0 atIndex:0];
        [e dispatchThreadgroups:MTLSizeMake(2048,1,1) threadsPerThreadgroup:MTLSizeMake(32,1,1)];
        [e endEncoding];
        [cb commit]; [cb waitUntilCompleted];
        CHECK(cb.status==(live ? MTLCommandBufferStatusCompleted : MTLCommandBufferStatusError));
        if (live) {
            for (unsigned i=0;i<65536;++i) {
                float want=alt ? (i^341)*0.5f-7 : i*2.f;
                CHECK(!memcmp((float *)b.contents+i,&want,4));
            }
            printf("CCS0 FC %u 65536/65536 bitwise\n",alt);
        }
    }
    return 0;
}
static int layered(id<MTLDevice>d,id<MTLCommandQueue>q,id<MTLHeap>h,BOOL live,BOOL indirect) {
    id<MTLLibrary> lib=library(d,@"tex_array");
    CHECK(lib);
    id<MTLComputePipelineState> cs=[d newComputePipelineStateWithFunction:
        [lib newFunctionWithName:@"array_write"] error:NULL];
    MTLRenderPipelineDescriptor *pd=[MTLRenderPipelineDescriptor new];
    pd.vertexFunction=[lib newFunctionWithName:@"array_vs"];
    pd.fragmentFunction=variant(lib,@"array_fs",indirect);
    pd.colorAttachments[0].pixelFormat=MTLPixelFormatBGRA8Unorm;
    CHECK(cs && pd.vertexFunction && pd.fragmentFunction);
    id<MTLRenderPipelineState> ps=[d newRenderPipelineStateWithDescriptor:pd error:NULL];
    CHECK(ps);
    MTLTextureDescriptor *td=[MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
        width:128 height:128 mipmapped:NO];
    td.storageMode=MTLStorageModeShared;
    td.textureType=MTLTextureType2DArray;
    td.arrayLength=4;
    td.usage=MTLTextureUsageShaderRead|MTLTextureUsageShaderWrite;
    id<MTLTexture> a=h ? [h newTextureWithDescriptor:td] : [d newTextureWithDescriptor:td];
    CHECK(a.arrayLength==4 && a.textureType==MTLTextureType2DArray);
    td.textureType=MTLTextureType2D;
    td.arrayLength=1;
    td.width=td.height=256;
    td.usage=MTLTextureUsageRenderTarget;
    id<MTLTexture> rt=h ? [h newTextureWithDescriptor:td] : [d newTextureWithDescriptor:td];
    CHECK(rt && (!h || (rt.heap==h && a.heap==h && a.heapOffset!=rt.heapOffset)));
    id<MTLBuffer> args=[d newBufferWithLength:64 options:0];
    CHECK(args);
    uint32_t words[]={0,4,128,4,0,4,1,0,0};
    // Fill after encoding so eager CPU expansion cannot pass the indirect test.
    memset(args.contents,0,sizeof(words));
    id<MTLCommandBuffer> cb=[q commandBuffer];
    id<MTLComputeCommandEncoder> c=[cb computeCommandEncoder];
    [c setComputePipelineState:cs];
    [c setTexture:a atIndex:0];
    MTLSize t=MTLSizeMake(32,1,1);
    if (indirect) [c dispatchThreadgroupsWithIndirectBuffer:args indirectBufferOffset:4 threadsPerThreadgroup:t];
    else [c dispatchThreadgroups:MTLSizeMake(4,128,4) threadsPerThreadgroup:t];
    [c endEncoding];
    memcpy(args.contents,words,16);
    [cb commit]; [cb waitUntilCompleted];
    CHECK(cb.status==(live ? MTLCommandBufferStatusCompleted : MTLCommandBufferStatusError));
    NSMutableData *data=[NSMutableData dataWithLength:262144];
    uint32_t *pixels=data.mutableBytes;
    if (live) {
        for (unsigned l=0;l<4;++l) {
            [a getBytes:pixels bytesPerRow:512 bytesPerImage:65536 fromRegion:MTLRegionMake2D(0,0,128,128)
                mipmapLevel:0 slice:l];
            for (unsigned i=0;i<16384;++i)
                CHECK(pixels[i]==(0xff000000u|((i%128)*2<<16)|((i/128)*2<<8)|(32+64*l)));
        }
        puts("CCS0 array 65536/65536 exact");
    }
    MTLRenderPassDescriptor *pass=[MTLRenderPassDescriptor renderPassDescriptor];
    pass.colorAttachments[0].texture=rt;
    pass.colorAttachments[0].loadAction=MTLLoadActionLoad;
    pass.colorAttachments[0].storeAction=MTLStoreActionStore;
    cb=[q commandBuffer];
    id<MTLRenderCommandEncoder> r=[cb renderCommandEncoderWithDescriptor:pass];
    CHECK(r);
    [r setRenderPipelineState:ps];
    [r setFragmentTexture:a atIndex:0];
    [r setFragmentSamplerState:[d newSamplerStateWithDescriptor:[MTLSamplerDescriptor new]] atIndex:0];
    if (indirect) [r drawPrimitives:MTLPrimitiveTypeTriangleStrip indirectBuffer:args indirectBufferOffset:20];
    else [r drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
    [r endEncoding];
    memcpy((uint8_t *)args.contents+20,words+5,16);
    [cb commit]; [cb waitUntilCompleted];
    CHECK(cb.status==(live ? MTLCommandBufferStatusCompleted : MTLCommandBufferStatusError));
    if (live) {
        [rt getBytes:pixels bytesPerRow:1024 fromRegion:MTLRegionMake2D(0,0,256,256) mipmapLevel:0];
        for (unsigned i=0;i<65536;++i) {
            unsigned x=i%256,y=i/256,b=32+64*((x>=128)+2*(y>=128)),g=2*(y%128),red=2*(x%128);
            CHECK(pixels[i]==(0xff000000u|(indirect ? (b/2<<16|g/2<<8|red/2) : (red<<16|g<<8|b))));
        }
        printf("RCS0 %s 65536/65536 exact\n",indirect?"indirect":"direct");
    }
    return 0;
}
static int heapTest(id<MTLDevice>d,id<MTLCommandQueue>q,BOOL live) {
    NSUInteger baseline=d.currentAllocatedSize;
    @autoreleasepool {
        MTLHeapDescriptor *desc=[MTLHeapDescriptor new];
        desc.storageMode=MTLStorageModeShared;
        desc.size=1048576;
        id<MTLHeap> h=[d newHeapWithDescriptor:desc];
        CHECK(h && h.currentAllocatedSize==desc.size && d.currentAllocatedSize==baseline+desc.size);
        MTLSizeAndAlign layout=[d heapBufferSizeAndAlignWithLength:4097 options:0];
        CHECK(layout.size==8192 && layout.align==4096);
        CHECK([h maxAvailableSizeWithAlignment:3]==0);
        @autoreleasepool {
            id<MTLBuffer> a=[h newBufferWithLength:1 options:0];
            id<MTLBuffer> b=[h newBufferWithLength:4097 options:0];
            CHECK(a && b.heapOffset==4096 && h.usedSize==12288);
            CHECK([h maxAvailableSizeWithAlignment:16384]==desc.size-16384);
            CHECK(![h newBufferWithLength:desc.size options:0]);
            [a setPurgeableState:MTLPurgeableStateVolatile];
            CHECK([a setPurgeableState:MTLPurgeableStateKeepCurrent]==MTLPurgeableStateVolatile);
            [a setPurgeableState:MTLPurgeableStateEmpty];
            CHECK([a setPurgeableState:MTLPurgeableStateNonVolatile]==MTLPurgeableStateEmpty);
            a=nil;
            id<MTLBuffer> reuse=[h newBufferWithLength:4096 options:0];
            CHECK(reuse && !reuse.heapOffset && b.heapOffset==4096);
        }
        CHECK([h setPurgeableState:MTLPurgeableStateVolatile]==MTLPurgeableStateNonVolatile);
        CHECK([h setPurgeableState:MTLPurgeableStateEmpty]!=MTLPurgeableStateKeepCurrent);
        CHECK([h setPurgeableState:MTLPurgeableStateNonVolatile]==MTLPurgeableStateEmpty);
        CHECK(d.currentAllocatedSize==baseline+desc.size);
        CHECK(!h.usedSize && [h maxAvailableSizeWithAlignment:4096]==desc.size);
        CHECK(!constants(d,q,h,live));
        CHECK(!layered(d,q,h,live,YES));
    }
    CHECK(d.currentAllocatedSize==baseline);
    puts("Heap aligned reuse, purge and accounting passed");
    return 0;
}
