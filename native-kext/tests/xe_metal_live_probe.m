// SPDX-License-Identifier: MIT
#import <Metal/Metal.h>
#import <IOSurface/IOSurface.h>
#import <IOKit/IOKitLib.h>
#include <unistd.h>
#include <time.h>
#include "../build/m1_air.inc"

static double now(void) { return clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW)/1e6; }
static BOOL finishAll(NSArray<id<MTLCommandBuffer>> *commands) {
    dispatch_semaphore_t done=dispatch_semaphore_create(0);
    NSCountedSet *finished=[NSCountedSet set];
    for (id<MTLCommandBuffer> cb in commands) {
        [cb addCompletedHandler:^(id<MTLCommandBuffer> result) {
            @synchronized(finished) { [finished addObject:result]; }
            dispatch_semaphore_signal(done);
        }];
    }
    dispatch_time_t deadline=dispatch_time(DISPATCH_TIME_NOW,10*NSEC_PER_SEC);
    for (id<MTLCommandBuffer> cb in commands) [cb commit];
    for (NSUInteger i=0;i<commands.count;i++) {
        if (dispatch_semaphore_wait(done,deadline)) {
            fprintf(stderr,"Metal completion timeout\n"); return NO;
        }
    }
    @synchronized(finished) {
        for (id<MTLCommandBuffer> cb in commands) {
            if ([finished countForObject:cb]!=1 || cb.status!=MTLCommandBufferStatusCompleted || cb.error) {
                fprintf(stderr,"command buffer callbacks=%lu status=%lu error=%s\n",(unsigned long)[finished countForObject:cb],
                    (unsigned long)cb.status,cb.error.description.UTF8String ?: "none");
                return NO;
            }
        }
    }
    return YES;
}
static BOOL finish(id<MTLCommandBuffer> cb) { return finishAll(@[cb]); }
static BOOL isTarget(id<MTLDevice> d) {
    if (!d.registryID || !d.hasUnifiedMemory) return NO;
    io_service_t service=IOServiceGetMatchingService(kIOMainPortDefault,IORegistryEntryIDMatching(d.registryID));
    if (!service) return NO;
    BOOL match=IOObjectConformsTo(service,"XeGraphics");
    IOObjectRelease(service);
    return match;
}
static id<MTLLibrary> library(id<MTLDevice> dev,const unsigned char *bytes,size_t size) {
    dispatch_data_t data=dispatch_data_create(bytes,size,NULL,DISPATCH_DATA_DESTRUCTOR_DEFAULT);
    NSError *error=nil;
    id<MTLLibrary> lib=[dev newLibraryWithData:data error:&error];
    if (!lib) fprintf(stderr,"metallib: %s\n",error.description.UTF8String ?: "load failed");
    return lib;
}
static BOOL blit(id<MTLDevice> dev,id<MTLCommandBuffer> cb) {
    const size_t size=256*1024;
    id<MTLBuffer> a=[dev newBufferWithLength:size options:0], b=[dev newBufferWithLength:size options:0];
    if (!a.contents || !b.contents || a.contents==b.contents) return NO;
    for (size_t i=0;i<size;i++) ((uint8_t *)a.contents)[i]=(uint8_t)(i*71^(i>>8)^(i>>16));
    memset(b.contents,0xa5,size);
    id<MTLBlitCommandEncoder> e=cb.blitCommandEncoder;
    id<MTLBuffer> gpu=[dev newBufferWithLength:size options:MTLResourceStorageModePrivate];
    if (!gpu || gpu.contents || gpu.storageMode!=MTLStorageModePrivate) return NO;
    [e copyFromBuffer:a sourceOffset:0 toBuffer:gpu destinationOffset:0 size:size];
    [e copyFromBuffer:gpu sourceOffset:0 toBuffer:b destinationOffset:0 size:size];
    [e endEncoding];
    if (!e || !finish(cb)) return NO;
    for (size_t i=0;i<size;i++) if (((uint8_t *)b.contents)[i]!=(uint8_t)(i*71^(i>>8)^(i>>16))) return NO;
    return YES;
}
static BOOL compute(id<MTLDevice> dev,id<MTLCommandBuffer> cb) {
    id<MTLFunction> fn=[library(dev,m1_vector,sizeof(m1_vector)) newFunctionWithName:@"vec_add"];
    if (!fn) return NO;
    NSError *error=nil;
    id<MTLComputePipelineState> p=[dev newComputePipelineStateWithFunction:fn error:&error];
    if (!p || p.maxTotalThreadsPerThreadgroup<64) { NSLog(@"compute PSO %@",error); return NO; }
    id<MTLBuffer> buffers[3];
    for (unsigned j=0;j<3;j++) {
        buffers[j]=[dev newBufferWithLength:4096*sizeof(float) options:0];
        float *v=buffers[j].contents;
        if (!v) return NO;
        for (unsigned i=0;i<4096;i++) v[i]=j==0 ? i*.5f : j==1 ? i+3.f : -1.f;
    }
    // Submit BCS -> CCS -> BCS on one queue with no intervening CPU wait.
    MTLCommandBufferDescriptor *desc=[MTLCommandBufferDescriptor new];
    desc.retainedReferences=NO;
    desc.errorOptions=MTLCommandBufferErrorOptionEncoderExecutionStatus;
    id<MTLCommandBuffer> upload=[cb.commandQueue commandBufferWithDescriptor:desc];
    id<MTLCommandBuffer> download=cb.commandQueue.commandBuffer;
    if (!upload || !download || upload.retainedReferences || upload.errorOptions!=desc.errorOptions) return NO;
    const NSUInteger size=4096*sizeof(float);
    id<MTLBuffer> src=[dev newBufferWithLength:size options:MTLResourceStorageModePrivate];
    id<MTLBuffer> dst=[dev newBufferWithLength:size options:MTLResourceStorageModePrivate];
    if (!src || !dst || src.contents || dst.contents) return NO;
    // Keep the upload's application resources alive through its callback.
    __attribute__((objc_precise_lifetime)) NSArray *owners=@[buffers[0],src];
    (void)owners;
    id<MTLBlitCommandEncoder> put=upload.blitCommandEncoder;
    if (!put) return NO;
    [put copyFromBuffer:buffers[0] sourceOffset:0 toBuffer:src destinationOffset:0 size:size];
    [put endEncoding];
    id<MTLComputeCommandEncoder> e=cb.computeCommandEncoder;
    [e setComputePipelineState:p];
    [e setBuffer:src offset:0 atIndex:0];
    [e setBuffer:buffers[1] offset:0 atIndex:1];
    [e setBuffer:dst offset:0 atIndex:2];
    [e dispatchThreads:MTLSizeMake(4096,1,1) threadsPerThreadgroup:MTLSizeMake(64,1,1)];
    id<MTLBuffer> tail=[dev newBufferWithLength:128*sizeof(float) options:0];
    if (!tail.contents) return NO;
    for (unsigned i=0;i<128;i++) ((float *)tail.contents)[i]=-1.f;
    [e setBuffer:tail offset:0 atIndex:2];
    [e dispatchThreads:MTLSizeMake(65,1,1) threadsPerThreadgroup:MTLSizeMake(64,1,1)];
    [e endEncoding];
    id<MTLBlitCommandEncoder> get=download.blitCommandEncoder;
    if (!get || !e) return NO;
    [get copyFromBuffer:dst sourceOffset:0 toBuffer:buffers[2] destinationOffset:0 size:size];
    [get endEncoding];
    if (!finishAll(@[upload,cb,download])) return NO;
    for (unsigned i=0;i<128;i++) if (((float *)tail.contents)[i]!=(i<65 ? i*1.5f+3.f : -1.f)) return NO;
    const float *out=buffers[2].contents;
    for (unsigned i=0;i<4096;i++) if (out[i]!=i*1.5f+3.f) return NO;
    return YES;
}
static BOOL pixels(const void *base,size_t stride) {
    if (!base || stride<1024) return NO;
    for (unsigned y=0;y<256;y++) for (unsigned x=0;x<256;x++) {
        // tri_vs projects to (64,160), (192,160), (64,96). No pixel center is on an edge.
        BOOL inside=x>=64 && y<160 && x+128<2*y+1;
        uint32_t expected=inside ? 0xffff0080u | ((uint32_t)lrint((x+.5)*255/256)<<8) : 0xff000000u;
        uint32_t actual;
        memcpy(&actual,(const uint8_t *)base+y*stride+4*x,4);
        if (actual!=expected) { fprintf(stderr,"pixel=%u,%u got=%08x expected=%08x\n",x,y,actual,expected); return NO; }
    }
    return YES;
}
static BOOL render(id<MTLDevice> dev,id<MTLCommandBuffer> cb,IOSurfaceRef surface) {
    id<MTLLibrary> lib=library(dev,m1_triangle,sizeof(m1_triangle));
    MTLRenderPipelineDescriptor *d=[MTLRenderPipelineDescriptor new];
    d.vertexFunction=[lib newFunctionWithName:@"tri_vs"];
    d.fragmentFunction=[lib newFunctionWithName:@"tri_fs"];
    if (!d.vertexFunction || !d.fragmentFunction) return NO;
    d.colorAttachments[0].pixelFormat=MTLPixelFormatBGRA8Unorm;
    NSError *error=nil;
    id<MTLRenderPipelineState> p=[dev newRenderPipelineStateWithDescriptor:d error:&error];
    if (!p) { NSLog(@"render PSO %@",error); return NO; }
    MTLTextureDescriptor *td=[MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm width:256 height:256 mipmapped:NO];
    td.storageMode=MTLStorageModeShared;
    td.usage=MTLTextureUsageRenderTarget;
    id<MTLTexture> t=surface ? [dev newTextureWithDescriptor:td iosurface:surface plane:0] : [dev newTextureWithDescriptor:td];
    if (!t || (surface && t.iosurface!=surface)) return NO;
    MTLRenderPassDescriptor *pass=[MTLRenderPassDescriptor renderPassDescriptor];
    pass.colorAttachments[0].texture=t;
    pass.colorAttachments[0].loadAction=MTLLoadActionClear;
    pass.colorAttachments[0].clearColor=MTLClearColorMake(0,0,0,1);
    pass.colorAttachments[0].storeAction=MTLStoreActionStore;
    id<MTLRenderCommandEncoder> e=[cb renderCommandEncoderWithDescriptor:pass];
    [e setRenderPipelineState:p];
    [e drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    [e endEncoding];
    if (!e || !finish(cb)) return NO;
    if (surface) {
        if (IOSurfaceLock(surface,kIOSurfaceLockReadOnly,NULL)) return NO;
        BOOL ok=pixels(IOSurfaceGetBaseAddress(surface),IOSurfaceGetBytesPerRow(surface));
        if (IOSurfaceUnlock(surface,kIOSurfaceLockReadOnly,NULL) || !ok) return NO;
    }
    NSMutableData *image=[NSMutableData dataWithLength:256*1024];
    [t getBytes:image.mutableBytes bytesPerRow:1024 fromRegion:MTLRegionMake2D(0,0,256,256) mipmapLevel:0];
    return pixels(image.bytes,1024);
}
int main(int argc,const char **argv) {
    @autoreleasepool {
        const char *stages[]={"device","blit","compute","render","iosurface","all"};
        unsigned selected=5;
        BOOL ordinary=argc==2 && !strcmp(argv[1],"--default-device");
        if (ordinary && (getenv("XE_MTL_LIVE") || !access("/Library/Preferences/org.hacktion.xemtl.enable",F_OK))) {
            puts("stage=device status=FAIL reason=override_present"); return 77;
        }
        if (!ordinary && argc!=1) {
            if (argc!=3 || strcmp(argv[1],"--stage")) return 64;
            for (selected=0;selected<6 && strcmp(argv[2],stages[selected]);selected++) {}
            if (selected==6) return 64;
        }
        if (!ordinary && (!getenv("XE_MTL_LIVE") || strcmp(getenv("XE_MTL_LIVE"),"1"))) {
            puts("stage=device 0.000ms status=FAIL reason=opt_in_required"); return 77;
        }
        id<MTLDevice> dev=nil;
        for (unsigned i=0;i<5;i++) {
            if (i && selected!=5 && i!=selected) continue;
            double start=now();
            BOOL ok=NO;
            @try {
                if (!i) {
                    dev=MTLCreateSystemDefaultDevice();
                    ok=isTarget(dev);
                } else {
                    id<MTLCommandQueue> q=dev.newCommandQueue;
                    id<MTLCommandBuffer> cb=q.commandBuffer;
                    if (cb && i==1) ok=blit(dev,cb);
                    if (cb && i==2) ok=compute(dev,cb);
                    if (cb && i==3) ok=render(dev,cb,NULL);
                    if (cb && i==4) {
                        IOSurfaceRef s=IOSurfaceCreate((__bridge CFDictionaryRef)@{(id)kIOSurfaceWidth:@256,(id)kIOSurfaceHeight:@256,
                            (id)kIOSurfaceBytesPerElement:@4,(id)kIOSurfaceBytesPerRow:@1024,(id)kIOSurfacePixelFormat:@(0x42475241)});
                        if (s) { @try { ok=render(dev,cb,s); } @finally { CFRelease(s); } }
                    }
                }
            } @catch (NSException *ex) { NSLog(@"%@",ex); }
            printf("stage=%s %.3fms status=%s registryID=%llu\n",stages[i],now()-start,ok ? "PASS":"FAIL",dev.registryID);
            fflush(stdout);
            if (!ok) return 1;
        }
        return 0;
    }
}
