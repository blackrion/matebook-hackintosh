// SPDX-License-Identifier: MIT
static int visibleTest(id<MTLDevice> d,id<MTLCommandQueue> q) {
    id<MTLLibrary> lib=library(d,@"dispatch");
    CHECK(lib);
    id<MTLFunction> a=[lib newFunctionWithName:@"add_values"], b=[lib newFunctionWithName:@"subtract_values"];
    CHECK(a && b && a.functionType==MTLFunctionTypeVisible && b.functionType==MTLFunctionTypeVisible);
    MTLComputePipelineDescriptor *desc=[MTLComputePipelineDescriptor new];
    desc.computeFunction=[lib newFunctionWithName:@"dispatch_visible"];
    MTLLinkedFunctions *linked=[MTLLinkedFunctions new];
    linked.functions=@[a,b];
    desc.linkedFunctions=linked;
    id<MTLComputePipelineState> p=[d newComputePipelineStateWithDescriptor:desc options:0 reflection:NULL error:NULL];
    CHECK(p && ![p functionHandleWithFunction:desc.computeFunction]);
    MTLVisibleFunctionTableDescriptor *td=[MTLVisibleFunctionTableDescriptor new];
    td.functionCount=3;
    CHECK(![p newVisibleFunctionTableWithDescriptor:td]);
    td.functionCount=2;
    id<MTLVisibleFunctionTable> table=[p newVisibleFunctionTableWithDescriptor:td];
    CHECK(table && p.threadExecutionWidth);
    id<MTLCommandBuffer> missing=[q commandBuffer];
    id<MTLComputeCommandEncoder> incomplete=[missing computeCommandEncoder];
    [incomplete setComputePipelineState:p];
    [incomplete setVisibleFunctionTable:table atBufferIndex:3];
    [incomplete dispatchThreadgroups:MTLSizeMake(64,1,1) threadsPerThreadgroup:MTLSizeMake(64,1,1)];
    [incomplete endEncoding];
    [missing commit];
    CHECK(missing.status==MTLCommandBufferStatusError);
    for (unsigned flip=0;flip<2;flip++) {
        [table setFunction:[p functionHandleWithFunction:flip ? b : a] atIndex:0];
        [table setFunction:[p functionHandleWithFunction:flip ? a : b] atIndex:1];
        id<MTLCommandBuffer> cb=[q commandBuffer];
        id<MTLComputeCommandEncoder> e=[cb computeCommandEncoder];
        [e setComputePipelineState:p];
        id<MTLBuffer> buf[3];
        for (unsigned i=0;i<3;i++) {
            buf[i]=[d newBufferWithLength:16384 options:0];
            CHECK(buf[i]);
            float *v=buf[i].contents;
            for (unsigned j=0;j<4096;j++) v[j]=i==0 ? j*.25f : i==1 ? ((j*17u>>3)&1) : -1;
            [e setBuffer:buf[i] offset:0 atIndex:i];
        }
        [e setVisibleFunctionTable:table atBufferIndex:3];
        [e dispatchThreadgroups:MTLSizeMake(64,1,1) threadsPerThreadgroup:MTLSizeMake(64,1,1)];
        [e endEncoding];
        [cb commit];
        [cb waitUntilCompleted];
        CHECK(cb.status==MTLCommandBufferStatusCompleted);
        for (unsigned j=0;j<4096;j++)
            CHECK(((float *)buf[2].contents)[j]==j*.25f+((((j*17u>>3)&1)^flip) ? -3.5f : 3.5f));
        printf("CCS0 visible order=%u 4096/4096 exact\n",flip);
    }
    return 0;
}

static MTLRenderPipelineDescriptor *graphPipeline(id<MTLDevice> d,BOOL second) {
    id<MTLLibrary> lib=library(d,second ? @"graph" : @"tri_render");
    MTLRenderPipelineDescriptor *pd=[MTLRenderPipelineDescriptor new];
    pd.vertexFunction=[lib newFunctionWithName:second ? @"graph_vs" : @"tri_vs"];
    pd.fragmentFunction=[lib newFunctionWithName:second ? @"graph_fs" : @"tri_fs"];
    MTLRenderPipelineColorAttachmentDescriptor *a=pd.colorAttachments[0];
    a.pixelFormat=second ? MTLPixelFormatRGB10A2Unorm : MTLPixelFormatBGRA8Unorm;
    if (second) {
        a.blendingEnabled=YES;
        a.sourceRGBBlendFactor=a.sourceAlphaBlendFactor=MTLBlendFactorSourceAlpha;
        a.destinationRGBBlendFactor=a.destinationAlphaBlendFactor=MTLBlendFactorOneMinusSourceAlpha;
    }
    return pd;
}
static unsigned unorm10(unsigned v) {
    return (v*1023+127)/255;
}
static int graphTest(id<MTLDevice> d,id<MTLCommandQueue> q, BOOL reverse) {
    id<MTLFence> fence=[d newFence];
    CHECK(fence && fence.device==d);
    id<MTLCommandBuffer> cb=[q commandBuffer];
    id<MTLTexture> tex[2];
    for (unsigned i=0;i<2;i++) {
        MTLRenderPipelineDescriptor *pd=graphPipeline(d,i);
        NSError *err=nil;
        id<MTLRenderPipelineState> p=[d newRenderPipelineStateWithDescriptor:pd error:&err];
        if (err) NSLog(@"%@",err);
        CHECK(p);
        NSDictionary *props=@{(id)kIOSurfaceWidth:@256,(id)kIOSurfaceHeight:@256,
            (id)kIOSurfaceBytesPerElement:@4,(id)kIOSurfaceBytesPerRow:@1024,
            (id)kIOSurfacePixelFormat:@(i ? 0 : 0x42475241)};
        id owner=CFBridgingRelease(IOSurfaceCreate((__bridge CFDictionaryRef)props));
        IOSurfaceRef s=(__bridge IOSurfaceRef)owner;
        CHECK(s && !IOSurfaceLock(s,0,NULL));
        uint32_t *pixels=IOSurfaceGetBaseAddress(s);
        for (int j=0;j<65536;j++) pixels[j]=i ? 0xdeadbeef : 0xff000000;
        CHECK(!IOSurfaceUnlock(s,0,NULL));
        MTLTextureDescriptor *td=[MTLTextureDescriptor texture2DDescriptorWithPixelFormat:pd.colorAttachments[0].pixelFormat
            width:256 height:256 mipmapped:NO];
        td.storageMode=MTLStorageModeShared;
        td.usage=MTLTextureUsageRenderTarget | (i ? 0 : MTLTextureUsageShaderRead);
        tex[i]=[d newTextureWithDescriptor:td iosurface:s plane:0];
        CHECK(tex[i]);
        MTLRenderPassDescriptor *pass=[MTLRenderPassDescriptor renderPassDescriptor];
        pass.colorAttachments[0].texture=tex[i];
        pass.colorAttachments[0].loadAction=MTLLoadActionLoad;
        pass.colorAttachments[0].storeAction=MTLStoreActionStore;
        id<MTLRenderCommandEncoder> e=[cb renderCommandEncoderWithDescriptor:pass];
        CHECK(e);
        [e setRenderPipelineState:p];
        if (!i) {
            [e setCullMode:MTLCullModeBack];
            [e setFrontFacingWinding:reverse ? MTLWindingClockwise : MTLWindingCounterClockwise];
        } else {
            [e waitForFence:fence beforeStages:MTLRenderStageFragment];
            [e setFragmentTexture:tex[0] atIndex:0];
            [e setFragmentSamplerState:[d newSamplerStateWithDescriptor:[MTLSamplerDescriptor new]] atIndex:0];
        }
        [e drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
        if (!i) [e updateFence:fence afterStages:MTLRenderStageFragment];
        [e endEncoding];
    }
    [cb commit];
    [cb waitUntilCompleted];
    CHECK(cb.status==MTLCommandBufferStatusCompleted);
    for (int i=0;i<2;i++) {
        IOSurfaceRef s=tex[i].iosurface;
        CHECK(!IOSurfaceLock(s,kIOSurfaceLockReadOnly,NULL));
        uint32_t *pixels=IOSurfaceGetBaseAddress(s);
        unsigned matches=0;
        for (int y=0;y<256;y++) for (int x=0;x<256;x++) {
            int dx=2*x+1-128,dy=319-2*y;
            BOOL hit=!reverse && dx>0 && dy>0 && dx+2*dy<256;
            unsigned g=((2*x+1)*255+256)/512;
            uint32_t expected=i ? (hit ? 0xc00003ffu | (unorm10(g)<<10) | (unorm10(128)<<20) : 0xc0000000u)
                                : (hit ? 0xffff0080u | (g<<8) : 0xff000000u);
            uint32_t actual=pixels[i ? tileIndex(x,y) : (unsigned)(256*y+x)];
            if (actual!=expected && matches==(unsigned)(256*y+x))
                fprintf(stderr,"pass %d (%d,%d) %08x expected %08x\n",i+1,x,y,actual,expected);
            matches+=actual==expected;
        }
        CHECK(!IOSurfaceUnlock(s,kIOSurfaceLockReadOnly,NULL));
        printf("RCS0 graph reverse=%d pass=%d %u/65536\n",reverse,i+1,matches);
        CHECK(matches==65536);
    }
    return 0;
}

static int asyncTest(id<MTLDevice> d) {
    id<MTLFunction> fn=[library(d,@"vec_add") newFunctionWithName:@"vec_add"];
    CHECK(fn);
    dispatch_group_t group=dispatch_group_create();
    NSMutableSet *threads=[NSMutableSet set];
    __block unsigned done=0, failed=0;
    void (^finish)(BOOL)=^(BOOL ok) {
        @synchronized(threads) {
            [threads addObject:NSThread.currentThread];
            done++;
            failed+=!ok || NSThread.isMainThread;
        }
        dispatch_group_leave(group);
    };
    for (unsigned i=0;i<4;i++) {
        dispatch_group_enter(group);
        [d newComputePipelineStateWithFunction:fn completionHandler:^(id<MTLComputePipelineState> p,NSError *err) {
            finish(p && !err && !runCompute(d,[d newCommandQueue],YES,p));
        }];
        dispatch_group_enter(group);
        MTLRenderPipelineDescriptor *pd=graphPipeline(d,NO);
        [d newRenderPipelineStateWithDescriptor:pd completionHandler:^(id<MTLRenderPipelineState> p,NSError *err) {
            finish(p && !err && !runRender(d,[d newCommandQueue],YES,p,NO,NULL,0));
        }];
        pd.vertexFunction=nil;
    }
    dispatch_group_enter(group);
    [d newRenderPipelineStateWithDescriptor:[MTLRenderPipelineDescriptor new]
        completionHandler:^(id<MTLRenderPipelineState> p,NSError *err) { finish(!p && err); }];
    CHECK(!dispatch_group_wait(group,dispatch_time(DISPATCH_TIME_NOW,30*NSEC_PER_SEC)));
    printf("Async callbacks=%u workers=%lu failures=%u\n",done,(unsigned long)threads.count,failed);
    CHECK(done==9 && threads.count>1 && !failed);
    return 0;
}
