// SPDX-License-Identifier: MIT
#import "../XeMTLDriver/Offline.h"

#define REQUIRE(x) do { if (!(x)) { fprintf(stderr, "capture failed: %s\n", #x); return 1; } } while (0)

int main(int argc, const char **argv) {
    @autoreleasepool {
        REQUIRE(argc == 3);
        NSBundle *bundle = [NSBundle bundleWithPath:@(argv[1])];
        REQUIRE([bundle load] && bundle.principalClass == NSClassFromString(@"XeMTLDevice"));
        id<MTLDevice> device = [(Class<XeDeviceFactory>)bundle.principalClass xeDeviceWithLiveTransport:NO];
        REQUIRE(device);
        // Initialize Metal's capture layer before obtaining the singleton.
        // Never substitute an enumerated device for the offline factory result.
        (void)MTLCopyAllDevices();
        MTLCaptureManager *manager = MTLCaptureManager.sharedCaptureManager;
        REQUIRE([manager supportsDestination:MTLCaptureDestinationGPUTraceDocument]);
        MTLCaptureDescriptor *desc = [MTLCaptureDescriptor new];
        desc.captureObject = device;
        desc.destination = MTLCaptureDestinationGPUTraceDocument;
        desc.outputURL = [NSURL fileURLWithPath:@(argv[2]) isDirectory:YES];
        NSError *error = nil;
        if (![manager startCaptureWithDescriptor:desc error:&error]) {
            fprintf(stderr, "capture target %s: %s\n", object_getClassName(device), error.description.UTF8String);
            return 1;
        }
        @try {
            REQUIRE(manager.isCapturing);
            id<MTLCommandQueue> queue = [device newCommandQueue];
            id<MTLCommandBuffer> cb = [queue commandBuffer];
            id<MTLBuffer> src = [device newBufferWithLength:4096 options:0];
            id<MTLBuffer> dst = [device newBufferWithLength:4096 options:0];
            id<MTLBlitCommandEncoder> blit = [cb blitCommandEncoder];
            REQUIRE(src && dst && blit);
            [blit copyFromBuffer:src sourceOffset:0 toBuffer:dst destinationOffset:0 size:4096];
            [blit endEncoding];
            [cb commit];
            [cb waitUntilCompleted];
            // Offline transport deliberately rejects hardware submission.
            REQUIRE(cb.status == MTLCommandBufferStatusError && cb.error);
        } @finally {
            [manager stopCapture];
        }
        REQUIRE(!manager.isCapturing);
        puts("Xe offline capture stopped");
    }
    return 0;
}
