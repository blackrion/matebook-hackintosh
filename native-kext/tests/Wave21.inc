// SPDX-License-Identifier: MIT
static int timedSubmit(id<MTLCommandBuffer> cb) {
    CHECK(cb.status==MTLCommandBufferStatusNotEnqueued && !cb.error &&
          !cb.kernelStartTime && !cb.kernelEndTime && !cb.GPUStartTime && !cb.GPUEndTime);
    __block unsigned completed=0;
    [cb addCompletedHandler:^(id<MTLCommandBuffer> b) {
        if (b.status==MTLCommandBufferStatusCompleted && !b.error && b.GPUEndTime) completed++;
    }];
    double before=now()*1e-9;
    [cb commit];
    [cb waitUntilCompleted];
    double after=now()*1e-9;
    CHECK(completed==1 && cb.status==MTLCommandBufferStatusCompleted && !cb.error);
    double a=cb.kernelStartTime,b=cb.kernelEndTime,c=cb.GPUStartTime,d=cb.GPUEndTime;
    printf("EXEC %.3f..%.3f GPU %.3f..%.3f wall %.3f us\n",
           (a-before)*1e6,(b-before)*1e6,(c-before)*1e6,(d-before)*1e6,(after-before)*1e6);
    CHECK(before<=a && a<b && b<=c && c<d && d<=after);
    return 0;
}

static int rejected(id<MTLCommandBuffer> cb) {
    __block unsigned errors=0;
    [cb addCompletedHandler:^(id<MTLCommandBuffer> b) {
        if (b.status==MTLCommandBufferStatusError && b.error) errors++;
    }];
    [cb commit];
    [cb waitUntilCompleted];
    CHECK(errors==1 && cb.status==MTLCommandBufferStatusError && [cb.error.domain isEqual:MTLCommandBufferErrorDomain]);
    CHECK(!cb.kernelStartTime && !cb.kernelEndTime && !cb.GPUStartTime && !cb.GPUEndTime);
    return 0;
}

static int columnTest(id<MTLDevice> dev,id<MTLCommandQueue> q) {
    id<MTLLibrary> lib=library(dev,@"/System/Library/Frameworks/MetalPerformanceShaders.framework/Frameworks/MPSMatrix.framework/Resources/default.metallib");
    id<MTLFunction> f=[lib newFunctionWithName:@"MPSMatrixLUColumnScale"];
    CHECK(f);
    id<MTLComputePipelineState> p=[dev newComputePipelineStateWithFunction:f error:NULL];
    CHECK(p && p.threadExecutionWidth==16);
    id<MTLBuffer> b[3];
    for (unsigned i=0;i<3;i++) {
        b[i]=[dev newBufferWithLength:16384 options:0];
        CHECK(b[i]);
    }
    float *values=b[0].contents, expected[4096];
    for (int i=0;i<4096;i++) {
        values[i]=i ? ((i*4051&4095)-2048)*.03125f+.015625f : -4.f;
        expected[i]=i && !(i&1) && i/2<2031 ? values[i]/values[0] : values[i];
    }
    for (unsigned test=0;test<3;test++) {
        uint32_t params[]={2031,1,test==1 ? UINT32_MAX : 8};
        memcpy(b[2].contents,params,sizeof(params));
        id<MTLCommandBuffer> cb=[q commandBuffer];
        id<MTLComputeCommandEncoder> e=[cb computeCommandEncoder];
        [e setComputePipelineState:test ? p : (id)[NSObject new]];
        for (unsigned i=0;i<3;i++) [e setBuffer:b[i] offset:0 atIndex:i];
        [e dispatchThreadgroups:MTLSizeMake(64,1,1) threadsPerThreadgroup:MTLSizeMake(64,1,1)];
        [e endEncoding];
        if (test<2) CHECK(!rejected(cb));
        else CHECK(!timedSubmit(cb));
    }
    CHECK(!memcmp(expected,values,sizeof(expected)));
    puts("MPSMatrixLUColumnScale CCS0 4096/4096 max_err=0");
    return 0;
}

static unsigned videoCode(unsigned x,unsigned y,unsigned c,BOOL ten) {
    unsigned seed=c==0 ? x*37+y*53+(x^y)*6 : c==1 ? x*17+y*73+(x*y)%97 : x*89+y*13+(x^y)*4;
    unsigned scale=ten ? 4 : 1;
    return 16*scale+seed%((c ? 224 : 219)*scale+1);
}

static int videoTest(id<MTLDevice> dev,id<MTLCommandQueue> q,BOOL ten,BOOL tiled) {
    id<MTLLibrary> lib=library(dev,ten ? @"yuv1" : @"yuv0");
    MTLRenderPipelineDescriptor *pd=[MTLRenderPipelineDescriptor new];
    pd.vertexFunction=[lib newFunctionWithName:@"yuv_vs"];
    pd.fragmentFunction=[lib newFunctionWithName:@"yuv_fs"];
    MTLPixelFormat fmt=tiled ? MTLPixelFormatRGB10A2Unorm : MTLPixelFormatBGRA8Unorm;
    pd.colorAttachments[0].pixelFormat=fmt;
    id<MTLRenderPipelineState> p=[dev newRenderPipelineStateWithDescriptor:pd error:NULL];
    CHECK(p);
    NSMutableArray *planes=[NSMutableArray array];
    unsigned offset=4096;
    for (unsigned i=0;i<2;i++) {
        unsigned side=256>>i, pitch=(ten ? 512 : 256)+64*(2+i+tiled);
        [planes addObject:@{(id)kIOSurfacePlaneWidth:@(side),(id)kIOSurfacePlaneHeight:@(side),
            (id)kIOSurfacePlaneBytesPerRow:@(pitch),(id)kIOSurfacePlaneBytesPerElement:@((1u<<ten)<<i),
            (id)kIOSurfacePlaneOffset:@(offset),(id)kIOSurfacePlaneSize:@(side*pitch)}];
        offset+=pitch*side+8192;
    }
    NSDictionary *props=@{(id)kIOSurfaceWidth:@256,(id)kIOSurfaceHeight:@256,
        (id)kIOSurfacePixelFormat:@(ten ? 'x420' : '420v'),(id)kIOSurfacePlaneInfo:planes,
        (id)kIOSurfaceAllocSize:@(offset)};
    id owner=CFBridgingRelease(IOSurfaceCreate((__bridge CFDictionaryRef)props));
    IOSurfaceRef src=(__bridge IOSurfaceRef)owner;
    CHECK(src && IOSurfaceGetPlaneCount(src)==2);
    id<MTLTexture> tex[2];
    for (unsigned i=0;i<2;i++) {
        MTLPixelFormat f=ten ? (i ? MTLPixelFormatRG16Unorm : MTLPixelFormatR16Unorm)
                             : (i ? MTLPixelFormatRG8Unorm : MTLPixelFormatR8Unorm);
        MTLTextureDescriptor *td=[MTLTextureDescriptor texture2DDescriptorWithPixelFormat:f width:256>>i height:256>>i mipmapped:NO];
        td.storageMode=MTLStorageModeShared;
        td.usage=MTLTextureUsageShaderRead;
        tex[i]=[dev newTextureWithDescriptor:td iosurface:src plane:i];
        CHECK(tex[i] && tex[i].iosurface==src && tex[i].iosurfacePlane==i && tex[i].width==td.width);
        CHECK(![dev newTextureWithDescriptor:td iosurface:src plane:1-i]);
        td.pixelFormat=MTLPixelFormatBGRA8Unorm;
        CHECK(![dev newTextureWithDescriptor:td iosurface:src plane:i]);
    }
    props=@{(id)kIOSurfaceWidth:@256,(id)kIOSurfaceHeight:@256,(id)kIOSurfaceBytesPerElement:@4,
            (id)kIOSurfaceBytesPerRow:@1024,(id)kIOSurfacePixelFormat:@(tiled ? 0 : 'BGRA')};
    id output=CFBridgingRelease(IOSurfaceCreate((__bridge CFDictionaryRef)props));
    IOSurfaceRef dst=(__bridge IOSurfaceRef)output;
    MTLTextureDescriptor *td=[MTLTextureDescriptor texture2DDescriptorWithPixelFormat:fmt width:256 height:256 mipmapped:NO];
    td.storageMode=MTLStorageModeShared;
    td.usage=MTLTextureUsageRenderTarget;
    MTLRenderPassDescriptor *pass=[MTLRenderPassDescriptor renderPassDescriptor];
    pass.colorAttachments[0].texture=[dev newTextureWithDescriptor:td iosurface:dst plane:0];
    pass.colorAttachments[0].loadAction=MTLLoadActionLoad;
    pass.colorAttachments[0].storeAction=MTLStoreActionStore;
    CHECK(pass.colorAttachments[0].texture);
    id<MTLCommandBuffer> bad=[q commandBuffer];
    id<MTLRenderCommandEncoder> invalid=[bad renderCommandEncoderWithDescriptor:pass];
    [invalid setRenderPipelineState:p];
    [invalid setFragmentTexture:tex[1] atIndex:0];
    [invalid drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    [invalid endEncoding];
    CHECK(!rejected(bad));
    for (unsigned truncate=0;truncate<=(unsigned)ten;truncate++) {
        // Mutate both planes after texture creation, including a real second
        // GPU run with the bottom two code bits removed.
        CHECK(!IOSurfaceLock(src,0,NULL));
        memset(IOSurfaceGetBaseAddress(src),0xcd,IOSurfaceGetAllocSize(src));
        for (unsigned i=0;i<2;i++) {
            uint8_t *base=IOSurfaceGetBaseAddressOfPlane(src,i);
            size_t pitch=IOSurfaceGetBytesPerRowOfPlane(src,i);
            for (unsigned y=0;y<(256u>>i);y++) for (unsigned x=0;x<(256u>>i);x++)
                for (unsigned c=0;c<=i;c++) {
                    unsigned code=videoCode(x,y,i+c,ten), j=(x<<i)+c;
                    if (ten) ((uint16_t *)(base+y*pitch))[j]=(truncate ? code&~3u : code)<<6;
                    else base[y*pitch+j]=code;
                }
        }
        CHECK(!IOSurfaceUnlock(src,0,NULL));
        id<MTLCommandBuffer> cb=[q commandBuffer];
        id<MTLRenderCommandEncoder> e=[cb renderCommandEncoderWithDescriptor:pass];
        [e setRenderPipelineState:p];
        for (unsigned i=0;i<2;i++) [e setFragmentTexture:tex[i] atIndex:i];
        [e setFragmentSamplerState:[dev newSamplerStateWithDescriptor:[MTLSamplerDescriptor new]] atIndex:0];
        [e drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
        [e endEncoding];
        CHECK(!timedSubmit(cb));
        CHECK(!IOSurfaceLock(dst,kIOSurfaceLockReadOnly,NULL));
        uint32_t *pixels=IOSurfaceGetBaseAddress(dst);
        int max=tiled ? 1023 : 255, passed=0,worst=0;
        double kr=ten ? .2627 : .2126,kb=ten ? .0593 : .0722,scale=ten ? 4 : 1;
        for (unsigned y=0;y<256;y++) for (unsigned x=0;x<256;x++) {
            double l=(videoCode(x,y,0,ten)/scale-16)/219;
            double u=(videoCode(x/2,y/2,1,ten)/scale-128)/224;
            double v=(videoCode(x/2,y/2,2,ten)/scale-128)/224;
            double r=l+2*(1-kr)*v,b=l+2*(1-kb)*u,rgb[]={r,(l-kr*r-kb*b)/(1-kr-kb),b};
            uint32_t px=pixels[tiled ? tileIndex(x,y) : y*256+x];
            int err=0;
            for (int c=0;c<3;c++) {
                int got=(px>>(tiled ? 10*c : 8*(2-c)))&max;
                int diff=abs(got-(int)lround(fmax(0,fmin(1,rgb[c]))*max));
                if (diff>err) err=diff;
            }
            if (err>worst) worst=err;
            passed+=err<=1 && (px>>(tiled ? 30 : 24))==(tiled ? 3u : 255u);
        }
        CHECK(!IOSurfaceUnlock(dst,kIOSurfaceLockReadOnly,NULL));
        printf("%s -> %s truncate=%u within_1=%d/65536 max_err=%d\n",ten ? "P010" : "NV12",
               tiled ? "RGB10A2 Tile4" : "BGRA8",truncate,passed,worst);
        CHECK(truncate ? passed<65000 : passed==65536);
    }
    return 0;
}
