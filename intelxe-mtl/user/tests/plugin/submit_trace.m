// clang -fobjc-arc -framework Foundation -framework Metal -framework IOKit submit_trace.m -o probe
// NVMTL_SUBMIT_TRACE_PATH=<new file> ./probe <candidate.bundle>
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <IOKit/IOKitLib.h>
#import <objc/runtime.h>

@protocol TraceDevice
- (instancetype)initWithAcceleratorPort:(mach_port_t)port;
@end

// Optional -DNVMTL_PIXEL_TEST -I<perf-suite> runs the unchanged pixel cases
// against the explicitly loaded candidate, before, during and after capture.
#ifdef NVMTL_PIXEL_TEST
#import <CoreImage/CoreImage.h>
#include <unistd.h>
static id<MTLDevice> candidate;
#define MTLCreateSystemDefaultDevice() candidate
#define main trace_pixels
#include "metal_pixel_regression.m"
#undef main
#undef MTLCreateSystemDefaultDevice
#endif

int main(int argc, char **argv) { @autoreleasepool {
    if (argc != 2 && (argc != 3 || strcmp(argv[2], "--split"))) return 2;
    NSBundle *bundle = [NSBundle bundleWithPath:@(argv[1])];
    if (![bundle load]) return 3;
    io_service_t port = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("NMXAccel"));
    if (!port) return 4;
    id<TraceDevice> instance = [[bundle classNamed:@"NVMTLDevice"] alloc];
    id<MTLDevice> device = (id)[instance initWithAcceleratorPort:port];
    IOObjectRelease(port);
    const char *image = device ? class_getImageName([device class]) : NULL;
    if (!image || ![[@(image) stringByResolvingSymlinksInPath] isEqual:bundle.executablePath.stringByResolvingSymlinksInPath]) return 5;
    fprintf(stderr, "Metal device image %s\n", image);
#ifdef NVMTL_PIXEL_TEST
    candidate = device;
    if (trace_pixels()) return 10;
    fprintf(stderr, "READY %d\n", getpid());
    if (getchar() == EOF) return 11;
    if (trace_pixels()) return 12;
#endif
    id<MTLCommandQueue> q = [device newCommandQueue];
    id<MTLEvent> event = [device newEvent];
    MTLTextureDescriptor *desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm width:64 height:64 mipmapped:YES];
    desc.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
    desc.storageMode = MTLStorageModePrivate;
    id<MTLTexture> a = [device newTextureWithDescriptor:desc], b = [device newTextureWithDescriptor:desc];
    id<MTLBuffer> out = [device newBufferWithLength:64*256 options:MTLResourceStorageModeShared];
    if (!q || !event || !a || !b || !out) return 6;
    id<MTLCommandBuffer> cb = [q commandBuffer];
    for (int i=0; i<2; ++i) {
        MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
        pass.colorAttachments[0].texture = a;
        pass.colorAttachments[0].loadAction = MTLLoadActionClear;
        pass.colorAttachments[0].clearColor = MTLClearColorMake(i, 0, 0, 1);
        pass.colorAttachments[0].storeAction = MTLStoreActionStore;
        [[cb renderCommandEncoderWithDescriptor:pass] endEncoding];
    }
    [cb encodeSignalEvent:event value:1];
    if (argc == 3) {
        // Not signaled at encoding time. This creates a wait-only part between
        // the two recordings without making the test rely on worker timing.
        id<MTLSharedEvent> gate = [device newSharedEvent];
        if (!gate) return 9;
        [cb encodeWaitForEvent:gate value:1];
        gate.signaledValue = 1;
    } else [cb encodeWaitForEvent:event value:1];
    id<MTLBlitCommandEncoder> blit = [cb blitCommandEncoder];
    [blit copyFromTexture:a sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0,0,0) sourceSize:MTLSizeMake(64,64,1) toTexture:b destinationSlice:0 destinationLevel:0 destinationOrigin:MTLOriginMake(0,0,0)];
    [blit generateMipmapsForTexture:b];
    [blit copyFromTexture:b sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0,0,0) sourceSize:MTLSizeMake(64,64,1) toBuffer:out destinationOffset:0 destinationBytesPerRow:256 destinationBytesPerImage:16384];
    [blit endEncoding];
    [cb commit]; [cb waitUntilCompleted];
    if (cb.status != MTLCommandBufferStatusCompleted) { NSLog(@"%@", cb.error); return 7; }
    const uint8_t *pixels = out.contents;
    for (int i=0; i<64*64; ++i) if (memcmp(pixels+4*i, "\xff\0\0\xff", 4)) return 8;
    puts("event CB, mip blits and 4096 pixels passed");
#ifdef NVMTL_PIXEL_TEST
    if (getchar() == EOF || trace_pixels()) return 13;
#endif
    return 0;
} }
