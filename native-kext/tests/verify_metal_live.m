// SPDX-License-Identifier: MIT
#import "../XeMTLDriver/Offline.h"
#import <IOSurface/IOSurface.h>
#include "../../native-metal/tests/image_audit.h"
#include <servers/bootstrap.h>
#include <unistd.h>
#include <time.h>
static uint64_t now(void) { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW); }
#define CHECK(x) do { if (!(x)) { fprintf(stderr,"line %d: %s\n", __LINE__, #x); return 1; } } while (0)

static id<MTLLibrary> library(id<MTLDevice> d, NSString *name) {
    NSData *data = [NSData dataWithContentsOfFile:name.isAbsolutePath?name:[NSString stringWithFormat:@"build/%@.metallib", name]];
    if (!data.length) return nil;
    dispatch_data_t blob = dispatch_data_create(data.bytes, data.length, NULL, DISPATCH_DATA_DESTRUCTOR_DEFAULT);
    return [d newLibraryWithData:blob error:NULL];
}

static id<MTLBinaryArchive> archive;
static id<MTLComputePipelineState> computePSO(id<MTLDevice> d,id<MTLFunction> f) {
    if (!archive) return [d newComputePipelineStateWithFunction:f error:NULL];
    MTLComputePipelineDescriptor *desc=[MTLComputePipelineDescriptor new];
    desc.computeFunction=f;
    desc.binaryArchives=@[archive];
    uint64_t start=now();
    id<MTLComputePipelineState> p=[d newComputePipelineStateWithDescriptor:desc
        options:MTLPipelineOptionFailOnBinaryArchiveMiss reflection:NULL error:NULL];
    printf("Archive direct %s %llu ns\n",f.name.UTF8String,now()-start);
    return p;
}

static int runCompute(id<MTLDevice> d,id<MTLCommandQueue> q,BOOL live,id<MTLComputePipelineState> p) {
    id<MTLCommandBuffer> cb = [q commandBuffer];
    id<MTLComputeCommandEncoder> e = [cb computeCommandEncoder];
    CHECK(e);
    [e setComputePipelineState:p];
    id<MTLBuffer> b[3];
    for (unsigned i = 0; i < 3; i++) {
        b[i] = [d newBufferWithLength:16388 options:MTLResourceStorageModeShared];
        CHECK(b[i].length == 16388 && b[i].contents && !((uintptr_t)b[i].contents & 4095));
        float *v = b[i].contents;
        v[0] = -111;
        for (unsigned j = 1; j <= 4096; j++) v[j] = i == 0 ? j * .25f : i == 1 ? (j % 73) * 2.f : -1.f;
        [e setBuffer:b[i] offset:4 atIndex:i];
    }
    [e dispatchThreadgroups:MTLSizeMake(64,1,1) threadsPerThreadgroup:MTLSizeMake(64,1,1)];
    [e endEncoding];
    [cb commit];
    [cb waitUntilCompleted];
    if (!live) { CHECK(cb.status == MTLCommandBufferStatusError && cb.error); return 0; }
    CHECK(cb.status == MTLCommandBufferStatusCompleted && !cb.error);
    float *out = b[2].contents;
    CHECK(out[0] == -111);
    for (unsigned j = 1; j <= 4096; j++) CHECK(out[j] == j * .25f + (j % 73) * 2.f);
    puts("Compute 4096/4096 exact");
    return 0;
}

static int compute(id<MTLDevice> d, id<MTLCommandQueue> q, BOOL live) {
    id<MTLFunction> fn = [library(d, @"vec_add") newFunctionWithName:@"vec_add"];
    uint64_t start=now();
    id<MTLComputePipelineState> p = computePSO(d,fn);
    uint64_t mid=now();
    id<XeISA> hot=(id)computePSO(d,fn);
    uint64_t end=now();
    printf("Compute first=%llu ns hot=%llu ns\n",mid-start,end-mid);
    CHECK(p && p.threadExecutionWidth == 16 && (archive || end-mid < 100000));
    CHECK([[hot xeCode:MTLFunctionTypeKernel] isEqual:[(id<XeISA>)p xeCode:MTLFunctionTypeKernel]]);
    return runCompute(d,q,live,p);
}

// Tile4 is stored as opaque 128-byte x 32-row tiles in the IOSurface.
static unsigned tileIndex(unsigned x, unsigned y) {
    unsigned tile = (y / 32) * 8 + x / 32;
    unsigned block = (y % 32 / 8) * 2 + x % 32 / 16;
    unsigned line = (y % 8 / 4) * 4 + x % 16 / 4;
    return tile * 1024 + block * 128 + line * 16 + (y % 4) * 4 + x % 4;
}

typedef struct {
    mach_msg_header_t header;
    mach_msg_body_t body;
    mach_msg_port_descriptor_t surface;
    uint32_t identity;
} SurfaceMessage;

// Independent RGBA gradients, alpha=1/3. Shader halves green before blending.
static uint32_t sampleAt(unsigned u,unsigned v) {
    return 0x55000000u | (u%85)*3 | ((v%32)*6<<8) | (((u/7 ^ v/11)&1 ? 192 : 12)<<16);
}
static uint32_t blendAt(unsigned x,unsigned y) {
    uint32_t src=sampleAt(x-64,159-y), dst=0xff1854ba, result=0;
    for (unsigned i=0;i<4;i++) {
        unsigned shift=i==3?24:(2-i)*8;
        unsigned c=((src>>(8*i))&255)/(i==1?2:1);
        result |= ((c + 2*((dst>>shift)&255) + 1)/3)<<shift;
    }
    return result;
}
static int verifyPixels(IOSurfaceRef s, BOOL tiled, unsigned scene) {
    CHECK(!IOSurfaceLock(s, kIOSurfaceLockReadOnly, NULL));
    const uint32_t *pixels = IOSurfaceGetBaseAddress(s);
    CHECK(pixels);
    unsigned matches = 0, inside = 0;
    for (int y = 0; y < 256; y++) for (int x = 0; x < 256; x++) {
        int dx = 2*x + 1 - 128, dy = 319 - 2*y;
        BOOL hit = dx > 0 && dy > 0 && dx + 2*dy < 256;
        unsigned green = ((2*x + 1)*255 + 256) / 512;
        uint32_t expected = hit ? 0xffff0080u | (green << 8) : 0xdeadbeef;
        if (hit && tiled) {
            green = ((2*x + 1)*1023 + 256) / 512;
            expected = 0xe00003ffu | (green << 10);
        }
        if (scene==2) hit=hit && x>=73 && y>=109;
        if (scene) expected=hit ? blendAt(x,y) : 0xff1854ba;
        uint32_t actual = pixels[tiled ? tileIndex(x,y) : 256*y+x];
        if (actual != expected && matches == (unsigned)(256*y+x))
            fprintf(stderr, "(%d,%d) %08x expected %08x\n", x,y,actual,expected);
        matches += actual == expected;
        inside += hit;
    }
    CHECK(!IOSurfaceUnlock(s, kIOSurfaceLockReadOnly, NULL));
    printf("Render %s IOSurface %u/65536 exact inside=%u\n", tiled ? "RGB10A2 Tile4" : "BGRA8", matches, inside);
    CHECK(matches == 65536 && (scene==2 ? inside>0 && inside<4096 : inside==4096));
    return 0;
}

static int consume(char *service, BOOL tiled) {
    mach_port_t receiver;
    CHECK(!bootstrap_check_in(bootstrap_port, service, &receiver));
    struct { SurfaceMessage msg; mach_msg_max_trailer_t trailer; } buffer = {0};
    SurfaceMessage *m = &buffer.msg;
    CHECK(!mach_msg(&m->header, MACH_RCV_MSG | MACH_RCV_TIMEOUT, 0, sizeof(buffer),
                    receiver, 15000, MACH_PORT_NULL));
    CHECK(m->header.msgh_id == 42 && m->header.msgh_size == sizeof(*m) &&
          (m->header.msgh_bits & MACH_MSGH_BITS_COMPLEX) && m->body.msgh_descriptor_count == 1 &&
          m->surface.type == MACH_MSG_PORT_DESCRIPTOR && m->surface.disposition == MACH_MSG_TYPE_PORT_SEND);
    __attribute__((objc_precise_lifetime)) id owner =
        CFBridgingRelease(IOSurfaceLookupFromMachPort(m->surface.name));
    IOSurfaceRef s = (__bridge IOSurfaceRef)owner;
    uint32_t expectedID = m->identity;
    mach_msg_destroy(&m->header);
    mach_port_mod_refs(mach_task_self(), receiver, MACH_PORT_RIGHT_RECEIVE, -1);
    CHECK(s && IOSurfaceGetID(s) == expectedID && IOSurfaceGetWidth(s) == 256 &&
          IOSurfaceGetHeight(s) == 256 && IOSurfaceGetBytesPerRow(s) == 1024 &&
          IOSurfaceGetBytesPerElement(s) == 4 && IOSurfaceGetAllocSize(s) >= 262144 &&
          IOSurfaceGetPixelFormat(s) == (tiled ? 0u : 0x42475241u));
    printf("Consumer pid=%d IOSurface=%u\n", getpid(), expectedID);
    return verifyPixels(s, tiled, 0);
}

static int runRender(id<MTLDevice> d,id<MTLCommandQueue> q,BOOL live,id<MTLRenderPipelineState> p, BOOL tiled, char *service, unsigned scene) {
    MTLPixelFormat format=tiled ? MTLPixelFormatRGB10A2Unorm : MTLPixelFormatBGRA8Unorm;
    NSDictionary *props = @{(id)kIOSurfaceWidth:@256, (id)kIOSurfaceHeight:@256,
        (id)kIOSurfaceBytesPerElement:@4, (id)kIOSurfaceBytesPerRow:@1024,
        (id)kIOSurfacePixelFormat:@(tiled ? 0 : 0x42475241)};
    id owner = CFBridgingRelease(IOSurfaceCreate((__bridge CFDictionaryRef)props));
    IOSurfaceRef s = (__bridge IOSurfaceRef)owner;
    CHECK(s && !IOSurfaceLock(s, 0, NULL));
    uint32_t *pixels = IOSurfaceGetBaseAddress(s);
    CHECK(pixels);
    for (int i = 0; i < 65536; i++) pixels[i] = scene ? 0xff1854ba : 0xdeadbeef;
    CHECK(!IOSurfaceUnlock(s, 0, NULL));
    MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:format
        width:256 height:256 mipmapped:NO];
    td.storageMode = MTLStorageModeShared;
    td.usage = MTLTextureUsageRenderTarget;
    CHECK(![d newTextureWithDescriptor:td iosurface:s plane:1]);
    id<MTLTexture> texture = [d newTextureWithDescriptor:td iosurface:s plane:0];
    CHECK(texture.iosurface == s && texture.width == 256);
    MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
    pass.colorAttachments[0].texture = texture;
    pass.colorAttachments[0].loadAction = MTLLoadActionLoad;
    pass.colorAttachments[0].storeAction = MTLStoreActionStore;
    id<MTLCommandBuffer> cb = [q commandBuffer];
    id<MTLRenderCommandEncoder> e = [cb renderCommandEncoderWithDescriptor:pass];
    CHECK(e);
    [e setRenderPipelineState:p];
    if (scene) {
        MTLTextureDescriptor *src=[MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
            width:128 height:128 mipmapped:NO];
        src.storageMode=MTLStorageModeShared;
        src.usage=MTLTextureUsageShaderRead;
        id<MTLTexture> t=[d newTextureWithDescriptor:src];
        uint32_t data[128*128];
        for (unsigned i=0;i<128*128;i++) data[i]=sampleAt(i%128,i/128);
        [t replaceRegion:MTLRegionMake2D(0,0,128,128) mipmapLevel:0 withBytes:data bytesPerRow:512];
        MTLSamplerDescriptor *sd=[MTLSamplerDescriptor new];
        id<MTLSamplerState> sampler=[d newSamplerStateWithDescriptor:sd];
        CHECK(sampler && t);
        sd.magFilter=MTLSamplerMinMagFilterLinear;
        CHECK(![d newSamplerStateWithDescriptor:sd]);
        [e setFragmentTexture:t atIndex:0];
        [e setFragmentSamplerState:sampler atIndex:0];
        if (scene==2) {
            float layer[]={1,1,0,0,1,.5,1,1}, clip[]={73,109,256,256};
            [e setVertexBytes:layer length:sizeof(layer) atIndex:0];
            [e setFragmentBytes:clip length:sizeof(clip) atIndex:1];
            memset(layer,0,sizeof(layer));
        }
    }
    [e drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    [e endEncoding];
    [cb commit];
    [cb waitUntilCompleted];
    if (!live) { CHECK(cb.status == MTLCommandBufferStatusError && cb.error); return 0; }
    CHECK(cb.status == MTLCommandBufferStatusCompleted && !cb.error);
    CHECK(IOSurfaceGetBaseAddress(s) == pixels);
    if (!service) return verifyPixels(s, tiled, scene);

    mach_port_t remote = MACH_PORT_NULL;
    for (unsigned i = 0; i < 100; ++i) {
        if (!bootstrap_look_up(bootstrap_port, service, &remote)) break;
        usleep(10000);
    }
    CHECK(MACH_PORT_VALID(remote));
    SurfaceMessage msg = {0};
    msg.header.msgh_bits = MACH_MSGH_BITS_COMPLEX | MACH_MSGH_BITS(MACH_MSG_TYPE_COPY_SEND, 0);
    msg.header.msgh_remote_port = remote;
    msg.header.msgh_id = 42;
    msg.body.msgh_descriptor_count = 1;
    msg.surface.type = MACH_MSG_PORT_DESCRIPTOR;
    msg.surface.disposition = MACH_MSG_TYPE_COPY_SEND;
    msg.surface.name = IOSurfaceCreateMachPort(s);
    msg.identity = IOSurfaceGetID(s);
    CHECK(MACH_PORT_VALID(msg.surface.name));
    kern_return_t kr = mach_msg(&msg.header, MACH_SEND_MSG | MACH_SEND_TIMEOUT,
        sizeof(msg), 0, MACH_PORT_NULL, 3000, MACH_PORT_NULL);
    mach_port_deallocate(mach_task_self(), msg.surface.name);
    mach_port_deallocate(mach_task_self(), remote);
    CHECK(!kr);
    printf("Producer pid=%d IOSurface=%u\n", getpid(), msg.identity);
    return 0;
}

static int render(id<MTLDevice> d, id<MTLCommandQueue> q, BOOL live, BOOL tiled, char *service, unsigned scene) {
    MTLPixelFormat format = tiled ? MTLPixelFormatRGB10A2Unorm : MTLPixelFormatBGRA8Unorm;
    id<MTLLibrary> lib = library(d, (@[@"tri_render",@"tex_blend",@"compositor"])[scene]);
    MTLRenderPipelineDescriptor *pd = [MTLRenderPipelineDescriptor new];
    pd.vertexFunction = [lib newFunctionWithName:(@[@"tri_vs",@"tex_vs",@"composite_vs"])[scene]];
    pd.fragmentFunction = [lib newFunctionWithName:(@[@"tri_fs",@"tex_fs",@"composite_fs"])[scene]];
    pd.colorAttachments[0].pixelFormat = format;
    if (scene) {
        MTLRenderPipelineColorAttachmentDescriptor *a=pd.colorAttachments[0];
        a.blendingEnabled=YES;
        CHECK(![d newRenderPipelineStateWithDescriptor:pd error:NULL]);
        a.sourceRGBBlendFactor=a.sourceAlphaBlendFactor=MTLBlendFactorSourceAlpha;
        a.destinationRGBBlendFactor=a.destinationAlphaBlendFactor=MTLBlendFactorOneMinusSourceAlpha;
    }
    if (archive) pd.binaryArchives=@[archive];
    uint64_t start=now();
    id<MTLRenderPipelineState> p = archive ? [d newRenderPipelineStateWithDescriptor:pd
        options:MTLPipelineOptionFailOnBinaryArchiveMiss reflection:NULL error:NULL] :
        [d newRenderPipelineStateWithDescriptor:pd error:NULL];
    uint64_t mid=now();
    id<XeISA> hot=(id)[d newRenderPipelineStateWithDescriptor:pd error:NULL];
    uint64_t end=now();
    printf("Render scene=%u first=%llu ns hot=%llu ns\n",scene,mid-start,end-mid);
    CHECK(p && hot && (archive || end-mid < 100000));
    for (unsigned i=1;i<=2;i++) CHECK([[hot xeCode:i] isEqual:[(id<XeISA>)p xeCode:i]]);
    return runRender(d,q,live,p, tiled, service, scene);
}

#include "Advanced.inc"
#include "Wave14.inc"
#include "Wave15.inc"

#include "Wave16.inc"
#include "Wave17.inc"
#include "Wave18.inc"
#include "Wave19.inc"
#include "Wave20.inc"
#include "Wave21.inc"
#include "Isolation.inc"
#include "Reflected.inc"

// Isolate deliberate misuse from the normal Metal lifecycle. The prototype
// must reject both overlapping encoders and a commit with an open encoder.
static int rejectionTests(id<MTLCommandQueue> q) {
    id<MTLCommandBuffer> bad = [q commandBuffer];
    id<MTLComputeCommandEncoder> e = [bad computeCommandEncoder];
    [e setBuffer:nil offset:NSUIntegerMax atIndex:3];
    [e endEncoding];
    [bad commit];
    CHECK(bad.status == MTLCommandBufferStatusError);
    CHECK(![bad computeCommandEncoder]);
    id<MTLCommandBuffer> unfinished = [q commandBuffer];
    id<MTLComputeCommandEncoder> active = [unfinished computeCommandEncoder];
    CHECK(active && ![unfinished computeCommandEncoder]);
    [active endEncoding];
    [unfinished commit];
    [unfinished waitUntilCompleted];
    CHECK(unfinished.status == MTLCommandBufferStatusError);

    id<MTLCommandBuffer> open = [q commandBuffer];
    id<MTLBlitCommandEncoder> blit = [open blitCommandEncoder];
    CHECK(blit && open.status == MTLCommandBufferStatusNotEnqueued);
    __block unsigned calls = 0;
    [open addCompletedHandler:^(id<MTLCommandBuffer> done) { (void)done; calls++; }];
    [open commit];
    CHECK(open.status == MTLCommandBufferStatusError && open.error);
    [blit endEncoding];
    [open commit];
    [open waitUntilCompleted];
    CHECK(calls == 1 && open.status == MTLCommandBufferStatusError);
    return 0;
}

int main(int argc, char **argv) {
    @autoreleasepool {
        if (argc == 4 && !strcmp(argv[1], "consume")) {
            CHECK(!strcmp(argv[2],"render") || !strcmp(argv[2],"tile4"));
            CHECK(!consume(argv[3], !strcmp(argv[2],"tile4")));
            CHECK(audit_passed(audit_loaded_images()));
            return 0;
        }
        char *service = argc == 4 ? argv[3] : NULL;
        NSArray *stages=@[@"reject",@"reflected",@"nv12",@"p010",@"column",@"visible",@"graph",@"async",@"offline",@"archive-build",@"archive-check",@"archive",@"ci-chain",@"volume",@"cube",@"arguments",@"sdf",@"constants",@"array",@"indirect",@"heap",@"msaa",@"glass",@"simd16",@"simd32",@"compute",@"tex_blend",@"ubo",@"render",@"tile4",
                           @"hdr",@"atomic",@"quartz",@"ci",@"stress",@"relay",@"mrt",@"slm",@"storage",@"sky"];
        CHECK((argc==3 || service) && [stages containsObject:@(argv[2])]);
        BOOL live = strcmp(argv[2],"reject") && strcmp(argv[2],"offline") && strcmp(argv[2],"archive-build") && strcmp(argv[2],"archive-check");
        NSBundle *bundle = [NSBundle bundleWithPath:@(argv[1])];
        CHECK([bundle load]);
        id<MTLDevice> d = [(Class<XeDeviceFactory>)bundle.principalClass xeDeviceWithLiveTransport:live];
        CHECK(d);
        id<MTLCommandQueue> q = [d newCommandQueue];
        CHECK(q);
        if (!strcmp(argv[2],"reject")) return rejectionTests(q);
        if (!strcmp(argv[2],"offline")) CHECK(!isolationTest(d));
        if (!strcmp(argv[2],"reflected")) {
            CHECK(getenv("XE_REFLECT_TAG"));
            for (unsigned n=0;n<6;n++) @autoreleasepool {
                CHECK(!reflectedCase(d,q,n,@(getenv("XE_REFLECT_TAG"))));
            }
        }
        if (!strcmp(argv[2],"column")) CHECK(!columnTest(d,q));
        if (!strcmp(argv[2],"nv12") || !strcmp(argv[2],"p010"))
            for (int tile=0;tile<2;tile++) CHECK(!videoTest(d,q,!strcmp(argv[2],"p010"),tile));
        if (!strcmp(argv[2],"async")) CHECK(!asyncTest(d));
        if (!strcmp(argv[2],"visible")) CHECK(!visibleTest(d,q));
        if (!strcmp(argv[2],"graph")) {
            CHECK(!graphTest(d,q,NO));
            CHECK(!graphTest(d,q,YES));
        }
        if (!strncmp(argv[2],"archive",7)) return archiveTest(d,q,!strcmp(argv[2],"archive-build"),live);
        if (!live || !strcmp(argv[2],"ci-chain")) CHECK(!convertRGB(d,q,live,YES));
        if (!live || !strcmp(argv[2],"constants")) CHECK(!constants(d,q,nil,live));
        if (!live || !strcmp(argv[2],"volume")) CHECK(!volumeTest(d,q,live,NO));
        if (!live || !strcmp(argv[2],"cube")) CHECK(!volumeTest(d,q,live,YES));
        if (!live || !strcmp(argv[2],"arguments")) CHECK(!argumentsTest(d,q,live));
        if (!live || !strcmp(argv[2],"sdf")) CHECK(!edgeGlass(d,q,live,YES,YES));
        if (!live || !strcmp(argv[2],"array")) CHECK(!layered(d,q,nil,live,NO));
        if (!live || !strcmp(argv[2],"indirect")) CHECK(!layered(d,q,nil,live,YES));
        if (!live || !strcmp(argv[2],"heap")) CHECK(!heapTest(d,q,live));
        CHECK(q && ![d newBufferWithLength:0 options:0]);
        if (live) CHECK(!rejectionTests(q));
        if (!live || !strcmp(argv[2],"msaa")) CHECK(!edgeGlass(d,q,live,NO,NO));
        if (!live || !strcmp(argv[2],"glass")) CHECK(!edgeGlass(d,q,live,YES,NO));
        if (!live || !strcmp(argv[2],"simd16")) CHECK(!simdgroup(d,q,live,16));
        if (!strcmp(argv[2],"simd32")) CHECK(!simdgroup(d,q,live,32));
        if (!live || !strcmp(argv[2],"hdr")) CHECK(!quad(d,q,live,YES));
        if (!live || !strcmp(argv[2],"atomic")) CHECK(!histogram(d,q,live,0));
        if (!live || !strcmp(argv[2],"quartz")) CHECK(!quad(d,q,live,NO));
        if (!live || !strcmp(argv[2],"ci")) CHECK(!convertRGB(d,q,live,NO));
        if (!live || !strcmp(argv[2],"relay")) CHECK(!relay(d,live));
        if (!strcmp(argv[2],"stress")) CHECK(!stress(d,live));
        if (!live || !strcmp(argv[2],"mrt")) {
            CHECK(!advancedRender(d,q,live,NO,NO));
            CHECK(!advancedRender(d,q,live,NO,YES));
        }
        if (!live || !strcmp(argv[2],"slm")) CHECK(!advancedCompute(d,q,live,NO));
        if (!live || !strcmp(argv[2],"storage")) CHECK(!advancedCompute(d,q,live,YES));
        if (!live || !strcmp(argv[2],"sky")) {
            CHECK(!advancedRender(d,q,live,YES,NO));
            CHECK(!advancedRender(d,q,live,YES,YES));
        }
        if (!live || !strcmp(argv[2],"compute")) CHECK(!compute(d,q,live));
        if (!live || !strcmp(argv[2],"render")) CHECK(!render(d,q,live,NO,service,0));
        if (!live || !strcmp(argv[2],"tile4")) CHECK(!render(d,q,live,YES,service,0));
        if (!live || !strcmp(argv[2],"tex_blend")) CHECK(!render(d,q,live,NO,NULL,1));
        if (!live || !strcmp(argv[2],"ubo")) CHECK(!render(d,q,live,NO,NULL,2));
        CHECK(audit_passed(audit_loaded_images()));
    }
    puts("Metal object lifecycle passed");
    return 0;
}
