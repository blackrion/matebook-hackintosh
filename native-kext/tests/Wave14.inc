// SPDX-License-Identifier: MIT
#include <pthread.h>
// Independent CPU reference for the explicit LOD shader.
static float red(unsigned x, unsigned y, unsigned level) {
    return level ? 4 + ((x ^ y) & 1) : 2.5f - ((x + 3*y) % 5)*0.25f;
}
static float bilinear(float u, float v, unsigned level) {
    unsigned n = 64 >> level;
    float x = fminf(n-1, fmaxf(0, u*n-0.5f)), y = fminf(n-1, fmaxf(0, v*n-0.5f));
    unsigned i=x, j=y;
    float a=x-i, b=y-j;
    return (1-b)*((1-a)*red(i,j,level)+a*red(i+1,j,level)) +
           b*((1-a)*red(i,j+1,level)+a*red(i+1,j+1,level));
}
static int quad(id<MTLDevice> d, id<MTLCommandQueue> q, BOOL live, BOOL hdr) {
    id<MTLLibrary> lib = library(d,hdr ? @"hdr_mipmap" :
        @"/System/Library/Frameworks/QuartzCore.framework/Resources/default.metallib");
    CHECK(lib);
    MTLRenderPipelineDescriptor *pd = [MTLRenderPipelineDescriptor new];
    pd.vertexFunction = [lib newFunctionWithName:hdr ? @"hdr_vs" : @"read_surf_vert"];
    pd.fragmentFunction = [lib newFunctionWithName:hdr ? @"hdr_fs" : @"read_surf_frag"];
    MTLRenderPipelineColorAttachmentDescriptor *a = pd.colorAttachments[0];
    a.pixelFormat = hdr ? MTLPixelFormatRGBA16Float : MTLPixelFormatBGRA8Unorm;
    if (!hdr) {
        a.blendingEnabled = YES;
        a.sourceRGBBlendFactor = a.sourceAlphaBlendFactor = MTLBlendFactorSourceAlpha;
        a.destinationRGBBlendFactor = a.destinationAlphaBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
    }
    id<MTLRenderPipelineState> p = [d newRenderPipelineStateWithDescriptor:pd error:NULL];
    CHECK(p);
    id<MTLTexture> dst;
    if (hdr) {
        NSDictionary *props = @{(id)kIOSurfaceWidth:@256, (id)kIOSurfaceHeight:@256,
            (id)kIOSurfaceBytesPerElement:@8, (id)kIOSurfaceBytesPerRow:@2048,
            (id)kIOSurfacePixelFormat:@(0x52476841)};
        IOSurfaceRef s = IOSurfaceCreate((__bridge CFDictionaryRef)props);
        CHECK(s);
        MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:a.pixelFormat
            width:256 height:256 mipmapped:NO];
        td.storageMode = MTLStorageModeShared;
        td.usage = MTLTextureUsageRenderTarget;
        dst = [d newTextureWithDescriptor:td iosurface:s plane:0];
        CFRelease(s);
    } else dst = surfaceTarget(d, MTLTextureUsageRenderTarget);
    CHECK(dst);
    unsigned side = hdr ? 64 : 256;
    MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:
        hdr ? MTLPixelFormatRGBA16Float : MTLPixelFormatRGBA8Unorm width:side height:side mipmapped:NO];
    td.storageMode = MTLStorageModeShared;
    td.usage = MTLTextureUsageShaderRead;
    if (hdr) {
        td.mipmapLevelCount = 3;
        CHECK(![d newTextureWithDescriptor:td]);
    }
    td.mipmapLevelCount = hdr ? 2 : 1;
    id<MTLTexture> src = [d newTextureWithDescriptor:td];
    CHECK(src && src.mipmapLevelCount == td.mipmapLevelCount);
    for (unsigned l=0; l<src.mipmapLevelCount; l++) {
        unsigned n=side>>l, pitch=n*(hdr?8:4)+16;
        NSMutableData *data = [NSMutableData dataWithLength:pitch*n];
        for (unsigned y=0;y<n;y++) {
            uint8_t *row=(uint8_t *)data.mutableBytes+y*pitch;
            for (unsigned x=0;x<n;x++) {
                if (hdr) ((_Float16 *)row)[4*x]=red(x,y,l);
                else ((uint32_t *)row)[x]=0xff000000u | x | y<<8 | (x^y)<<16;
            }
        }
        [src replaceRegion:MTLRegionMake2D(0,0,n,n) mipmapLevel:l withBytes:data.bytes bytesPerRow:pitch];
    }
    MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
    pass.colorAttachments[0].texture = dst;
    pass.colorAttachments[0].loadAction = MTLLoadActionLoad;
    pass.colorAttachments[0].storeAction = MTLStoreActionStore;
    id<MTLCommandBuffer> cb = [q commandBuffer];
    id<MTLRenderCommandEncoder> e = [cb renderCommandEncoderWithDescriptor:pass];
    CHECK(e);
    [e setRenderPipelineState:p];
    [e setFragmentTexture:src atIndex:0];
    if (hdr) {
        MTLSamplerDescriptor *sd = [MTLSamplerDescriptor new];
        sd.minFilter = sd.magFilter = MTLSamplerMinMagFilterLinear;
        sd.mipFilter = MTLSamplerMipFilterLinear;
        sd.lodMaxClamp = 0.5f;
        CHECK(![d newSamplerStateWithDescriptor:sd]);
        sd.lodMaxClamp = 1;
        id<MTLSamplerState> sampler = [d newSamplerStateWithDescriptor:sd];
        CHECK(sampler);
        [e setFragmentSamplerState:sampler atIndex:0];
    } else {
        uint32_t level=0;
        [e setFragmentBytes:&level length:4 atIndex:0];
    }
    [e drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
    [e endEncoding];
    CHECK(!finish(d,cb,live));
    if (!live) return 0;
    CHECK(!IOSurfaceLock(dst.iosurface,kIOSurfaceLockReadOnly,NULL));
    const uint32_t *out=IOSurfaceGetBaseAddress(dst.iosurface);
    unsigned exact=0;
    for (unsigned y=0;y<256;y++) for (unsigned x=0;x<256;x++) {
        unsigned i=256*y+x;
        if (hdr) {
            float u=(x+0.5f)/256, v=(y+0.5f)/256;
            float a0=bilinear(u,v,0), a1=bilinear(u,v,1);
            _Float16 want[]={a0,a1,bilinear(u+1.f/128,v+1.f/128,0),(a0+a1)/2};
            exact+=!memcmp(out+2*i,want,8);
        } else exact+=out[i]==(0xff000000u | x<<16 | y<<8 | (x^y));
    }
    CHECK(!IOSurfaceUnlock(dst.iosurface,kIOSurfaceLockReadOnly,NULL));
    printf("%s exact %u/65536\n",hdr?"RGBA16Float bilinear LOD 0/1/0.5":"QuartzCore read_surf",exact);
    CHECK(exact==65536);
    return 0;
}

static int convertRGB(id<MTLDevice> d, id<MTLCommandQueue> q, BOOL live, BOOL chain) {
    id<MTLLibrary> lib=library(d,@"/System/Library/Frameworks/CoreImage.framework/Resources/default.metallib");
    id<MTLFunction> f=[lib newFunctionWithName:@"convert_rgb8_to_rgba8_texture"];
    id<MTLComputePipelineState> p=[d newComputePipelineStateWithFunction:f error:NULL];
    id<MTLTexture> dst=surfaceTarget(d,MTLTextureUsageShaderWrite);
    id<MTLBuffer> params=[d newBufferWithLength:12 options:0], rgb=[d newBufferWithLength:768*256 options:0];
    CHECK(lib && f && p && dst && params && rgb);
    memcpy(params.contents,(uint32_t[]){256,768,1024},12);
    uint8_t *bytes=rgb.contents;
    for (unsigned i=0;i<65536;i++) for (unsigned c=0;c<3;c++)
        bytes[3*i+c]=(i%256)*37+(i/256)*13+c*79+((i%256)^(i/256))*c;
    id<MTLBuffer> intermediate=nil;
    if (chain) {
        id<MTLFunction> buffer=[lib newFunctionWithName:@"convert_rgb8_to_rgba8_buffer"];
        id<MTLComputePipelineState> first=[d newComputePipelineStateWithFunction:buffer error:NULL];
        intermediate=[d newBufferWithLength:262144 options:0];
        CHECK(first && intermediate);
        id<MTLCommandBuffer> pass=[q commandBuffer];
        id<MTLComputeCommandEncoder> encoder=[pass computeCommandEncoder];
        [encoder setComputePipelineState:first];
        [encoder setBuffer:params offset:0 atIndex:0];
        [encoder setBuffer:rgb offset:0 atIndex:1];
        [encoder setBuffer:intermediate offset:0 atIndex:2];
        [encoder dispatchThreadgroups:MTLSizeMake(2,256,1) threadsPerThreadgroup:MTLSizeMake(32,1,1)];
        [encoder endEncoding];
        CHECK(!finish(d,pass,live));
        ((uint32_t *)params.contents)[1]=1024;
    }
    id<MTLCommandBuffer> cb=[q commandBuffer];
    id<MTLComputeCommandEncoder> e=[cb computeCommandEncoder];
    [e setComputePipelineState:p];
    [e setBuffer:params offset:0 atIndex:0];
    [e setBuffer:intermediate ?: rgb offset:0 atIndex:1];
    [e setTexture:dst atIndex:0];
    [e dispatchThreadgroups:MTLSizeMake(2,256,1) threadsPerThreadgroup:MTLSizeMake(32,1,1)];
    [e endEncoding];
    CHECK(!finish(d,cb,live));
    if (!live) return 0;
    CHECK(!IOSurfaceLock(dst.iosurface,kIOSurfaceLockReadOnly,NULL));
    const uint32_t *out=IOSurfaceGetBaseAddress(dst.iosurface);
    unsigned exact=0;
    for (unsigned i=0;i<65536;i++) {
        uint32_t expected=0xff000000u;
        for (unsigned c=0;c<3;c++) {
            unsigned j=3*(i%256)+c;
            unsigned value=!chain ? bytes[3*i+c] : j%4==3 ? 255 : bytes[768*(i/256)+3*(j/4)+j%4];
            expected |= value<<(16-8*c);
        }
        exact+=out[i]==expected;
    }
    CHECK(!IOSurfaceUnlock(dst.iosurface,kIOSurfaceLockReadOnly,NULL));
    printf("CoreImage RGB8 %sto BGRA8 exact %u/65536\n",chain?"via RGBA8 ":"",exact);
    CHECK(exact==65536);
    return 0;
}

static int histogram(id<MTLDevice> d, id<MTLCommandQueue> q, BOOL live, unsigned seed) {
    id<MTLFunction> fn=[library(d,@"atomic_hist") newFunctionWithName:@"atomic_hist"];
    id<MTLComputePipelineState> p=[d newComputePipelineStateWithFunction:fn error:NULL];
    id<MTLBuffer> keys=[d newBufferWithLength:4096*4 options:0], bins=[d newBufferWithLength:19*4 options:0];
    CHECK(fn && p && keys && bins);
    uint32_t expected[19]={0};
    expected[18]=0xdeadbeef;
    memcpy(bins.contents,expected,sizeof(expected));
    for (unsigned i=0;i<4096;i++) {
        uint32_t k=(i*4051+29+seed*101)%8191;
        ((uint32_t *)keys.contents)[i]=k;
        expected[k%16]++;
        if (k>expected[16]) expected[16]=k;
        expected[17]+=k;
    }
    id<MTLCommandBuffer> cb=[q commandBuffer];
    id<MTLComputeCommandEncoder> e=[cb computeCommandEncoder];
    [e setComputePipelineState:p];
    [e setBuffer:keys offset:0 atIndex:0];
    [e setBuffer:bins offset:0 atIndex:2];
    [e dispatchThreadgroups:MTLSizeMake(64,1,1) threadsPerThreadgroup:MTLSizeMake(64,1,1)];
    [e endEncoding];
    CHECK(!finish(d,cb,live));
    if (live) {
        CHECK(!memcmp(bins.contents,expected,sizeof(expected)));
        printf("CCS0 atomic 4096 exact 16/16 max+sum+guard seed=%u\n",seed);
    }
    return 0;
}

typedef struct { void *device; unsigned index; BOOL live; int result; } Job;
static void *worker(void *arg) {
    Job *job=arg;
    @autoreleasepool {
        id<MTLDevice> d=(__bridge id)job->device;
        id<MTLCommandQueue> q=[d newCommandQueue];
        for (unsigned i=0;i<20;i++) @autoreleasepool {
            job->result=histogram(d,q,job->live,1+job->index*20+i);
            if (job->result) break;
        }
    }
    return NULL;
}
static int stress(id<MTLDevice> d, BOOL live) {
    pthread_t threads[4];
    Job jobs[4];
    unsigned n=0;
    for (;n<4;n++) {
        jobs[n]=(Job){(__bridge void *)d,n,live,1};
        if (pthread_create(threads+n,NULL,worker,jobs+n)) break;
    }
    int failed=n!=4;
    for (unsigned i=0;i<n;i++) failed |= pthread_join(threads[i],NULL) || jobs[i].result;
    CHECK(!failed);
    printf("4 threads x 20 %s passed\n",live?"live submissions":"offline encodes");
    return 0;
}
