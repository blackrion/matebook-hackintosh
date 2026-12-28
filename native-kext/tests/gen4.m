// SPDX-License-Identifier: MIT
#import "../XeMTLDriver/Offline.h"
#import "../XeMTLDriver/XeTransport.h"
#import "compiler/isa_cache.h"
#import <IOSurface/IOSurface.h>
#include <dlfcn.h>

// Replace only the offline device's transport. Never open an accelerator.
@protocol TestTransport
- (void)setTransport:(const XeTransport *)transport;
@end
static __typeof__(nm_encode) *encode;
static unsigned calls;
#define REQUIRE(x) do { if (!(x)) { fprintf(stderr,"gen4:%d %s\n",__LINE__,#x); abort(); } } while (0)
#define CHECK(x) REQUIRE(x)
#include "FixtureObjects.inc"
static int finish(id<MTLDevice> device,id<MTLCommandBuffer> cb,BOOL live) {
    (void)device; (void)live;
    [cb commit];
    [cb waitUntilCompleted];
    return cb.status!=MTLCommandBufferStatusCompleted;
}
#include "Reflected.inc"

static unsigned fixture;
static void saveArena(const void *bytes) {
    NSString *path=[NSString stringWithFormat:@"build/reflected%u.bin",fixture];
    REQUIRE([[NSData dataWithBytes:bytes length:XeRT] writeToFile:path atomically:YES]);
}
static bool inspect(const nm_pipeline *p,const nm_bindings *b,const void *arena,
                    const XeBinding *out,unsigned count,void *depth) {
    if (fixture) {
        NSMutableData *mem=[NSMutableData dataWithBytes:arena length:XeRT];
        size_t size=0;
        REQUIRE(encode(p,b,mem.mutableBytes,XeRT,&size)==NM_OK && size && size<=4096);
        saveArena(mem.bytes);
        return true;
    }
    REQUIRE(count==4 && !depth && p->reflection.colors==4 && p->reflection.attribute_mask==255);
    REQUIRE(p->reflection.stages[1].sampler_mask==15 && b->stages[1].textures[1].format==NM_R32F);
    REQUIRE(b->independent_blend && b->vertices==4 && b->strip);
    NSMutableData *copy=[NSMutableData dataWithBytes:arena length:XeRT];
    size_t bytes=0;
    REQUIRE(encode(p,b,copy.mutableBytes,XeRT,&bytes)==NM_OK && bytes && !(bytes%4) && bytes<=4096);
    const uint32_t *dw=copy.bytes,*s=dw+0x3200/4,*blend=dw+0x3180/4+1;
    REQUIRE(dw[bytes/4-1]==0x05000000);
    REQUIRE(((s[3]>>6)&7)==0 && ((s[7]>>6)&7)==1 && ((s[11]>>6)&7)==4);
    const float white[]={1,1,1,1};
    REQUIRE(s[10]==0x2880 && !memcmp(dw+0x5880/4,white,sizeof(white)));
    REQUIRE(((s[13]>>1)&7)==4 && ((s[12]>>14)&63)==9);
    const unsigned src[]={3,1,1,1}, dst[]={19,1,17,1};
    for (unsigned i=0;i<4;i++) {
        REQUIRE(out[i].pages && out[i].length==XePlane);
        unsigned op=i==3 ? 4 : 0;
        REQUIRE(blend[2*i]==(((unsigned)(i!=2)<<31)|(src[i]<<26)|(dst[i]<<21)|
            (op<<18)|(src[i]<<13)|(dst[i]<<8)|(op<<5)));
    }
    size_t j=0;
    while (j<bytes/4 && dw[j]!=0x7809000f) j++;
    REQUIRE(j+17<=bytes/4);
    const unsigned formats[]={133,199,208,132,1,2,64,0};
    for (unsigned i=0;i<8;i++)
        REQUIRE(dw[j+1+2*i]==((i<<26)|(1<<25)|(formats[i]<<16)));
    saveArena(dw);
    nm_bindings missing=*b;
    missing.stages[1].samplers[3]=NM_UNBOUND;
    REQUIRE(encode(p,&missing,copy.mutableBytes,XeRT,&bytes)==NM_MISSING && !bytes);
    calls++;
    return true;
}
static const XeTransport capture={.generic=inspect};

int main(int argc,char **argv) {
    @autoreleasepool {
        REQUIRE(argc==3 && getenv("XE_REFLECT_TAG"));
        NSBundle *bundle=[NSBundle bundleWithPath:@(argv[1])];
        REQUIRE([bundle load]);
        void *handle=dlopen(bundle.executablePath.fileSystemRepresentation,RTLD_NOW|RTLD_NOLOAD);
        REQUIRE(handle && (encode=dlsym(handle,"nm_encode")));
        id<MTLDevice> d=[(Class<XeDeviceFactory>)bundle.principalClass xeDeviceWithLiveTransport:NO];
        [(id<TestTransport>)d setTransport:&capture];
        NSData *data=[NSData dataWithContentsOfFile:@(argv[2])];
        REQUIRE(data.length);
        dispatch_data_t blob=dispatch_data_create(data.bytes,data.length,NULL,DISPATCH_DATA_DESTRUCTOR_DEFAULT);
        id<MTLLibrary> lib=[d newLibraryWithData:blob error:NULL];
        NSString *tag=@(getenv("XE_REFLECT_TAG"));
        MTLRenderPipelineDescriptor *pd=[MTLRenderPipelineDescriptor new];
        pd.vertexFunction=[lib newFunctionWithName:[tag stringByAppendingString:@"streams"]];
        pd.fragmentFunction=[lib newFunctionWithName:[tag stringByAppendingString:@"filters"]];
        REQUIRE(pd.vertexFunction && pd.fragmentFunction);
        MTLVertexDescriptor *vd=[MTLVertexDescriptor vertexDescriptor];
        const MTLVertexFormat fmt[]={MTLVertexFormatFloat2,MTLVertexFormatUChar4Normalized,
            MTLVertexFormatHalf2,MTLVertexFormatHalf4,MTLVertexFormatInt4,MTLVertexFormatUInt4,
            MTLVertexFormatFloat3,MTLVertexFormatFloat4};
        const unsigned stride[]={8,4,4,8,16,16,12,16};
        for (unsigned i=0;i<8;i++) {
            vd.attributes[i].format=fmt[i]; vd.attributes[i].bufferIndex=i;
            vd.layouts[i].stride=stride[i];
        }
        pd.vertexDescriptor=vd;
        MTLRenderPassDescriptor *pass=[MTLRenderPassDescriptor renderPassDescriptor];
        MTLTextureDescriptor *td=[MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
            width:256 height:256 mipmapped:NO];
        td.storageMode=MTLStorageModeShared; td.usage=MTLTextureUsageRenderTarget;
        for (unsigned i=0;i<4;i++) {
            MTLRenderPipelineColorAttachmentDescriptor *a=pd.colorAttachments[i];
            a.pixelFormat=td.pixelFormat; a.blendingEnabled=i!=2;
            a.sourceRGBBlendFactor=a.sourceAlphaBlendFactor=i ? MTLBlendFactorOne : MTLBlendFactorSourceAlpha;
            a.destinationRGBBlendFactor=a.destinationAlphaBlendFactor=i ? MTLBlendFactorOne : MTLBlendFactorOneMinusSourceAlpha;
            if (i==3) a.rgbBlendOperation=a.alphaBlendOperation=MTLBlendOperationMax;
            NSDictionary *props=@{(id)kIOSurfaceWidth:@256,(id)kIOSurfaceHeight:@256,
                (id)kIOSurfaceBytesPerRow:@1024,(id)kIOSurfaceBytesPerElement:@4,(id)kIOSurfacePixelFormat:@0x42475241};
            id owner=CFBridgingRelease(IOSurfaceCreate((__bridge CFDictionaryRef)props));
            pass.colorAttachments[i].texture=[d newTextureWithDescriptor:td iosurface:(__bridge IOSurfaceRef)owner plane:0];
            pass.colorAttachments[i].loadAction=MTLLoadActionLoad;
            pass.colorAttachments[i].storeAction=MTLStoreActionStore;
        }
        pd.colorAttachments[3].alphaBlendOperation=MTLBlendOperationMin;
        REQUIRE(![d newRenderPipelineStateWithDescriptor:pd error:NULL]);
        pd.colorAttachments[3].alphaBlendOperation=MTLBlendOperationMax;
        id<MTLRenderPipelineState> p=[d newRenderPipelineStateWithDescriptor:pd error:NULL];
        REQUIRE(p);
        id<MTLCommandBuffer> cb=[[d newCommandQueue] commandBuffer];
        id<MTLRenderCommandEncoder> e=[cb renderCommandEncoderWithDescriptor:pass];
        REQUIRE(e);
        [e setRenderPipelineState:p];
        for (unsigned i=0;i<8;i++) [e setVertexBuffer:[d newBufferWithLength:4*stride[i] options:0] offset:0 atIndex:i];
        td.usage=MTLTextureUsageShaderRead;
        td.pixelFormat=MTLPixelFormatRGBA8Unorm;
        [e setFragmentTexture:[d newTextureWithDescriptor:td] atIndex:0];
        td.pixelFormat=MTLPixelFormatDepth32Float;
        [e setFragmentTexture:[d newTextureWithDescriptor:td] atIndex:1];
        const MTLSamplerAddressMode modes[]={MTLSamplerAddressModeRepeat,MTLSamplerAddressModeMirrorRepeat,
            MTLSamplerAddressModeClampToBorderColor,MTLSamplerAddressModeClampToEdge};
        for (unsigned i=0;i<4;i++) {
            MTLSamplerDescriptor *s=[MTLSamplerDescriptor new];
            s.sAddressMode=modes[i]; s.borderColor=MTLSamplerBorderColorOpaqueWhite;
            if (i==3) {
                s.compareFunction=MTLCompareFunctionLess;
                s.minFilter=s.magFilter=MTLSamplerMinMagFilterLinear;
            }
            [e setFragmentSamplerState:[d newSamplerStateWithDescriptor:s] atIndex:i];
        }
        [e drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
        [e endEncoding]; [cb commit]; [cb waitUntilCompleted];
        REQUIRE(cb.status==MTLCommandBufferStatusCompleted && calls==1);
        printf("ISA ABI %d %s reflection, 8 streams, 4 MRT, PCF and sampler DWORDs passed\n",NM_ISA_ABI,tag.UTF8String);
        for (unsigned n=0;n<6;n++) @autoreleasepool {
            fixture=n+1;
            REQUIRE(!reflectedCase(d,[d newCommandQueue],n,tag,YES));
        }
        dlclose(handle);
    }
    return 0;
}
