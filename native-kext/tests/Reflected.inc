// SPDX-License-Identifier: MIT
// This executable links Metal only. All compilation and execution go through
// MTLDevice and its encoders, including the system framework libraries.
static id<MTLTexture> reflectedSource(id<MTLDevice> d,unsigned fixture,unsigned index) {
    MTLTextureDescriptor *td=[MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
        width:256 height:256 mipmapped:NO];
    td.storageMode=MTLStorageModeShared; td.usage=MTLTextureUsageShaderRead;
    id<MTLTexture> t=[d newTextureWithDescriptor:td];
    NSMutableData *src=[NSMutableData dataWithLength:262144];
    uint32_t *v=src.mutableBytes;
    for (unsigned i=0;i<65536;i++) {
        unsigned x=i%256,y=i/256;
        v[i]=fixture==2 ? (index ? 0xff00:255) :
            index ? y<<8 : 0xff000000|x|((x^y)<<16)|(fixture==5 ? y<<8 : 0);
    }
    [t replaceRegion:MTLRegionMake2D(0,0,256,256) mipmapLevel:0 withBytes:v bytesPerRow:1024];
    return t;
}

static int reflectedCase(id<MTLDevice> d,id<MTLCommandQueue> q,unsigned n,NSString *tag,BOOL captureOnly) {
    NSString *path=n==4 ? @"/System/Library/PrivateFrameworks/SkyLight.framework/Resources/SkyLightShaders.air64.metallib" :
        n==5 ? @"/System/Library/Frameworks/QuartzCore.framework/Resources/default.metallib" : @"generic";
    id<MTLLibrary> lib=library(d,path);
    CHECK(lib);
    NSString *first=(@[@"weighted",@"channels",@"project",@"planes",@"SimpleColorVertex",@"read_surf_vert"])[n];
    NSString *second=(@[@"",@"",@"overlay",@"split",@"SimpleColorFragment",@"read_surf_frag"])[n];
    if (n<4) { first=[tag stringByAppendingString:first]; second=[tag stringByAppendingString:second]; }
    id<MTLFunction> f=[lib newFunctionWithName:first];
    CHECK(f);
    printf("reflected %s\n",first.UTF8String);
    id<MTLCommandBuffer> cb=[q commandBuffer];
    id<MTLTexture> target=n ? surfaceTarget(d,n==1 ? MTLTextureUsageShaderWrite:MTLTextureUsageRenderTarget) : nil;
    id<MTLTexture> other=nil,z=nil;
    if (n<2) {
        id<MTLComputePipelineState> p=[d newComputePipelineStateWithFunction:f error:NULL];
        CHECK(p);
        id<MTLComputeCommandEncoder> e=[cb computeCommandEncoder];
        [e setComputePipelineState:p];
        if (!n) {
            id<MTLBuffer> a=[d newBufferWithLength:16384 options:0], b=[d newBufferWithLength:16384 options:0];
            id<MTLBuffer> out=[d newBufferWithLength:16388 options:0];
            CHECK(a && b && out);
            for (unsigned i=0;i<4096;i++) {
                ((float *)a.contents)[i]=i; ((float *)b.contents)[i]=3*i;
            }
            ((uint32_t *)out.contents)[4096]=0xdeadbeef;
            [e setBuffer:a offset:0 atIndex:2]; [e setBuffer:b offset:0 atIndex:7];
            [e setBuffer:out offset:0 atIndex:13];
            float factors[]={2,7};
            [e setBytes:factors length:8 atIndex:30];
            [e dispatchThreadgroups:MTLSizeMake(128,1,1) threadsPerThreadgroup:MTLSizeMake(32,1,1)];
            [e endEncoding]; CHECK(!finish(d,cb,YES));
            if (captureOnly) return 0;
            for (unsigned i=0;i<4096;i++) CHECK(((float *)out.contents)[i]==5*i+7);
            CHECK(((uint32_t *)out.contents)[4096]==0xdeadbeef);
            puts("CCS0 4096/4096 max_err=0"); return 0;
        }
        [e setTexture:reflectedSource(d,n,0) atIndex:3];
        [e setTexture:reflectedSource(d,n,1) atIndex:7];
        [e setTexture:target atIndex:12];
        [e dispatchThreadgroups:MTLSizeMake(8,256,1) threadsPerThreadgroup:MTLSizeMake(32,1,1)];
        [e endEncoding];
    } else {
        MTLRenderPipelineDescriptor *pd=[MTLRenderPipelineDescriptor new];
        pd.vertexFunction=f; pd.fragmentFunction=[lib newFunctionWithName:second];
        CHECK(pd.fragmentFunction);
        MTLRenderPipelineColorAttachmentDescriptor *a=pd.colorAttachments[0];
        a.pixelFormat=MTLPixelFormatBGRA8Unorm;
        MTLRenderPassDescriptor *pass=[MTLRenderPassDescriptor renderPassDescriptor];
        pass.colorAttachments[0].texture=target;
        pass.colorAttachments[0].loadAction=MTLLoadActionLoad;
        pass.colorAttachments[0].storeAction=MTLStoreActionStore;
        if (n==2 || n==4) {
            MTLVertexDescriptor *vd=[MTLVertexDescriptor vertexDescriptor];
            vd.attributes[0].format=MTLVertexFormatFloat4; vd.attributes[0].bufferIndex=4;
            vd.attributes[1].format=MTLVertexFormatFloat2; vd.attributes[1].bufferIndex=8;
            vd.layouts[4].stride=16; vd.layouts[8].stride=8; pd.vertexDescriptor=vd;
        }
        if (n==2) {
            CHECK(!IOSurfaceLock(target.iosurface,0,NULL));
            memset(IOSurfaceGetBaseAddress(target.iosurface),0,262144);
            CHECK(!IOSurfaceUnlock(target.iosurface,0,NULL));
            a.blendingEnabled=YES;
            a.sourceRGBBlendFactor=a.sourceAlphaBlendFactor=MTLBlendFactorSourceAlpha;
            a.destinationRGBBlendFactor=a.destinationAlphaBlendFactor=MTLBlendFactorOneMinusSourceAlpha;
        }
        if (n==3) {
            pd.colorAttachments[1].pixelFormat=MTLPixelFormatRGB10A2Unorm;
            pd.depthAttachmentPixelFormat=MTLPixelFormatDepth32Float;
            NSDictionary *props=@{(id)kIOSurfaceWidth:@256,(id)kIOSurfaceHeight:@256,
                (id)kIOSurfaceBytesPerRow:@1024,(id)kIOSurfaceBytesPerElement:@4,(id)kIOSurfacePixelFormat:@0};
            id owner=CFBridgingRelease(IOSurfaceCreate((__bridge CFDictionaryRef)props));
            MTLTextureDescriptor *td=[MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGB10A2Unorm
                width:256 height:256 mipmapped:NO];
            td.usage=MTLTextureUsageRenderTarget; td.storageMode=MTLStorageModeShared;
            other=[d newTextureWithDescriptor:td iosurface:(__bridge IOSurfaceRef)owner plane:0];
            td.storageMode=MTLStorageModePrivate; td.pixelFormat=MTLPixelFormatDepth32Float;
            z=[d newTextureWithDescriptor:td]; CHECK(other && z);
            pass.colorAttachments[1].texture=other; pass.colorAttachments[1].loadAction=MTLLoadActionLoad;
            pass.colorAttachments[1].storeAction=MTLStoreActionStore;
            pass.depthAttachment.texture=z; pass.depthAttachment.clearDepth=1;
            pass.depthAttachment.loadAction=MTLLoadActionClear; pass.depthAttachment.storeAction=MTLStoreActionStore;
        }
        id<MTLRenderPipelineState> p=[d newRenderPipelineStateWithDescriptor:pd error:NULL];
        CHECK(p);
        id<MTLRenderCommandEncoder> e=[cb renderCommandEncoderWithDescriptor:pass];
        CHECK(e); [e setRenderPipelineState:p];
        if (n==2 || n==4) {
            id<MTLBuffer> wide=[d newBufferWithLength:64 options:0], narrow=[d newBufferWithLength:32 options:0];
            for (unsigned i=0;i<4;i++) {
                float x=(int)(i&1)*2-1,y=(int)(i&2)-1;
                float v[]={n==4 ? 1:x,n==4 ? .5f:y,.25f,1}, u[]={n==4 ? x:(x+1)/2,n==4 ? y:(1-y)/2};
                memcpy((float *)wide.contents+i*4,v,16); memcpy((float *)narrow.contents+i*2,u,8);
            }
            [e setVertexBuffer:wide offset:0 atIndex:4]; [e setVertexBuffer:narrow offset:0 atIndex:8];
        }
        if (n==2) {
            float scale[]={1,1,1,1}, tint[]={1,1,1,128.f/255};
            [e setVertexBytes:scale length:16 atIndex:9]; [e setFragmentBytes:tint length:16 atIndex:9];
            [e setFragmentTexture:reflectedSource(d,n,0) atIndex:2];
            [e setFragmentTexture:reflectedSource(d,n,1) atIndex:5];
            [e setFragmentSamplerState:[d newSamplerStateWithDescriptor:[MTLSamplerDescriptor new]] atIndex:1];
            [e setScissorRect:(MTLScissorRect){37,29,176,168}];
        } else if (n==3) {
            MTLDepthStencilDescriptor *ds=[MTLDepthStencilDescriptor new];
            ds.depthWriteEnabled=YES; ds.depthCompareFunction=MTLCompareFunctionLess;
            [e setDepthStencilState:[d newDepthStencilStateWithDescriptor:ds]];
        } else {
            float u[1024]={0};
            if (n==4) {
                u[0]=u[5]=u[15]=1; u[14]=.5f; [e setVertexBytes:u length:sizeof(u) atIndex:1];
            } else {
                [e setFragmentBytes:u length:sizeof(u) atIndex:0];
                [e setFragmentTexture:reflectedSource(d,n,0) atIndex:0];
            }
        }
        [e drawPrimitives:n==3 ? MTLPrimitiveTypeTriangle:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:n==3 ? 6:4];
        [e endEncoding];
    }
    CHECK(!finish(d,cb,YES));
    if (captureOnly) return 0;
    CHECK(!IOSurfaceLock(target.iosurface,kIOSurfaceLockReadOnly,NULL));
    uint32_t *pixels=IOSurfaceGetBaseAddress(target.iosurface);
    for (unsigned i=0;i<65536;i++) {
        unsigned x=i%256,y=i/256;
        uint32_t want=n==2 ? (x>=37 && x<213 && y>=29 && y<197 ? 0x40808000 : 0) :
            n==3 ? (x<121 ? 0xffff00ff:0xffff0000) : n==4 ? 0xffff8040 : 0xff000000|(x<<16)|(y<<8)|(x^y);
        CHECK(pixels[i]==want);
    }
    CHECK(!IOSurfaceUnlock(target.iosurface,kIOSurfaceLockReadOnly,NULL));
    if (n==3) {
        CHECK(!IOSurfaceLock(other.iosurface,kIOSurfaceLockReadOnly,NULL));
        uint32_t *rgb=IOSurfaceGetBaseAddress(other.iosurface);
        NSData *depth=[(id)z valueForKey:@"z"]; CHECK(depth.length==262144);
        for (unsigned i=0;i<65536;i++) {
            unsigned j=tileIndex(i%256,i/256);
            CHECK(rgb[j]==(i/256<87 ? 0xfffffc00u:0xc00ffc00u));
            CHECK(((const float *)depth.bytes)[j]==.25f);
        }
        CHECK(!IOSurfaceUnlock(other.iosurface,kIOSurfaceLockReadOnly,NULL));
        puts("Tile4 RGB10A2 + D32 both 65536/65536");
    }
    printf("%s BGRA8 65536/65536\n",first.UTF8String);
    return 0;
}
