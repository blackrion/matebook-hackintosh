// SPDX-License-Identifier: MIT
static int argumentsTest(id<MTLDevice>d,id<MTLCommandQueue>q,BOOL live) {
    id<MTLFunction> f=[library(d,@"volume") newFunctionWithName:@"arg_scale"];
    id<MTLArgumentEncoder> e=[f newArgumentEncoderWithBufferIndex:0];
    CHECK(e && e.encodedLength==24 && e.alignment==8);
    @try {
        [f newArgumentEncoderWithBufferIndex:1];
        CHECK(NO);
    } @catch (NSException *exception) {
        CHECK([exception.name isEqual:NSInvalidArgumentException]);
    }
    id<MTLComputePipelineState> p=[d newComputePipelineStateWithFunction:f error:NULL];
    id<MTLBuffer> args=[d newBufferWithLength:32 options:0];
    id<MTLBuffer> src=[d newBufferWithLength:16388 options:0];
    id<MTLBuffer> dst=[d newBufferWithLength:16392 options:0];
    CHECK(p && args && src && dst);
    [e setArgumentBuffer:args offset:16];
    CHECK(![e constantDataAtIndex:2]);
    [e setArgumentBuffer:args offset:8];
    [e setBuffer:src offset:4 atIndex:0];
    [e setBuffer:dst offset:8 atIndex:1];
    CHECK(![e constantDataAtIndex:0] && ![e constantDataAtIndex:4]);
    *(uint32_t *)[e constantDataAtIndex:2]=4096;
    *(float *)[e constantDataAtIndex:3]=-1.5f;
    uint64_t *va=(uint64_t *)args.contents+1;
    CHECK(va[0]==0x102000004ull && va[1]==0x203000008ull);
    float *x=(float *)src.contents+1,*y=(float *)dst.contents+2;
    for (int i=0;i<4096;i++) { x[i]=(i-2048)*0.03125f+0.015625f; y[i]=-99999; }
    for (int valid=0;valid<=1;valid++) {
        va[0]^=1ull<<32;
        id<MTLCommandBuffer> cb=[q commandBuffer];
        id<MTLComputeCommandEncoder> c=[cb computeCommandEncoder];
        [c setComputePipelineState:p];
        [c setBuffer:args offset:8 atIndex:0];
        [c useResource:src usage:MTLResourceUsageRead];
        [c useResource:dst usage:MTLResourceUsageWrite];
        [c dispatchThreadgroups:MTLSizeMake(64,1,1) threadsPerThreadgroup:MTLSizeMake(64,1,1)];
        [c endEncoding]; [cb commit]; [cb waitUntilCompleted];
        CHECK(cb.status==(valid && live ? MTLCommandBufferStatusCompleted : MTLCommandBufferStatusError));
    }
    if (live) {
        for (int i=0;i<4096;i++) CHECK(y[i]==x[i]*-1.5f);
        puts("CCS0 ArgumentEncoder A64 4096/4096 exact max_err=0");
    }
    return 0;
}
static int volumeTest(id<MTLDevice>d,id<MTLCommandQueue>q,BOOL live,BOOL cube) {
    id<MTLLibrary> lib=library(d,@"volume");
    id<MTLComputePipelineState> cs=[d newComputePipelineStateWithFunction:
        [lib newFunctionWithName:cube ? @"cube_write" : @"volume_write"] error:NULL];
    MTLRenderPipelineDescriptor *pd=[MTLRenderPipelineDescriptor new];
    pd.vertexFunction=[lib newFunctionWithName:@"quad_vs"];
    pd.fragmentFunction=[lib newFunctionWithName:cube ? @"cube_fs" : @"volume_fs"];
    pd.colorAttachments[0].pixelFormat=MTLPixelFormatBGRA8Unorm;
    id<MTLRenderPipelineState> ps=[d newRenderPipelineStateWithDescriptor:pd error:NULL];
    CHECK(cs && ps);
    MTLTextureDescriptor *td=[MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
        width:64 height:64 mipmapped:NO];
    td.storageMode=MTLStorageModeShared;
    td.textureType=cube ? MTLTextureTypeCube : MTLTextureType3D;
    td.depth=cube ? 1 : 8;
    td.usage=MTLTextureUsageShaderRead|MTLTextureUsageShaderWrite;
    id<MTLTexture> a=[d newTextureWithDescriptor:td];
    CHECK(a && a.textureType==td.textureType && a.depth==td.depth && a.arrayLength==1);
    td.textureType=MTLTextureType2D;
    td.depth=1;
    td.width=td.height=256;
    td.usage=MTLTextureUsageRenderTarget;
    id<MTLTexture> rt=[d newTextureWithDescriptor:td];
    CHECK(rt);
    id<MTLCommandBuffer> cb=[q commandBuffer];
    id<MTLComputeCommandEncoder> c=[cb computeCommandEncoder];
    [c setComputePipelineState:cs];
    [c setTexture:a atIndex:0];
    [c dispatchThreadgroups:MTLSizeMake(2,64,cube?6:8) threadsPerThreadgroup:MTLSizeMake(32,1,1)];
    [c endEncoding]; [cb commit]; [cb waitUntilCompleted];
    CHECK(cb.status==(live ? MTLCommandBufferStatusCompleted : MTLCommandBufferStatusError));
    if (live) {
        NSMutableData *raw=[NSMutableData dataWithLength:131072];
        uint32_t *texels=raw.mutableBytes;
        if (!cube) [a getBytes:texels bytesPerRow:256 bytesPerImage:16384
            fromRegion:MTLRegionMake3D(0,0,0,64,64,8) mipmapLevel:0 slice:0];
        for (unsigned z=0;z<(cube ? 6u : 8u);z++) {
            if (cube) [a getBytes:texels+4096*z bytesPerRow:256 bytesPerImage:16384
                fromRegion:MTLRegionMake2D(0,0,64,64) mipmapLevel:0 slice:z];
            for (unsigned i=0;i<4096;i++)
                CHECK(texels[4096*z+i]==(0xff000000u | (i%64)<<18 | (i/64)<<10 | (16+32*z)));
        }
    }
    MTLRenderPassDescriptor *pass=[MTLRenderPassDescriptor renderPassDescriptor];
    pass.colorAttachments[0].texture=rt;
    pass.colorAttachments[0].loadAction=MTLLoadActionLoad;
    pass.colorAttachments[0].storeAction=MTLStoreActionStore;
    cb=[q commandBuffer];
    id<MTLRenderCommandEncoder> r=[cb renderCommandEncoderWithDescriptor:pass];
    [r setRenderPipelineState:ps];
    [r setFragmentTexture:a atIndex:0];
    [r setFragmentSamplerState:[d newSamplerStateWithDescriptor:[MTLSamplerDescriptor new]] atIndex:0];
    [r drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
    [r endEncoding]; [cb commit]; [cb waitUntilCompleted];
    CHECK(cb.status==(live ? MTLCommandBufferStatusCompleted : MTLCommandBufferStatusError));
    if (live) {
        NSMutableData *data=[NSMutableData dataWithLength:262144];
        uint32_t *pixels=data.mutableBytes;
        [rt getBytes:pixels bytesPerRow:1024 fromRegion:MTLRegionMake2D(0,0,256,256) mipmapLevel:0];
        unsigned mask=0;
        for (unsigned i=0;i<65536;i++) {
            unsigned x=i%256,y=i/256,z=(x/64+4*((y/64)%2))%(cube?6:8);
            mask|=1u<<z;
            CHECK(pixels[i]==(0xff000000u | (x%64)<<18 | (y%64)<<10 | (16+32*z)));
        }
        CHECK(mask==(cube ? 63u : 255u));
        printf("CCS0 + RCS0 %s 65536/65536 exact mask=%x\n",cube?"cube":"3D",mask);
    }
    return 0;
}
