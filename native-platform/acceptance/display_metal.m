// SPDX-License-Identifier: MIT
#import <Foundation/Foundation.h>
#import <CoreGraphics/CoreGraphics.h>
#import <Metal/Metal.h>

int main(void) {
    @autoreleasepool {
        CGDirectDisplayID ids[16];
        uint32_t count = 0;
        if (CGGetActiveDisplayList(16, ids, &count) != kCGErrorSuccess) return 1;
        NSMutableDictionary *result = [NSMutableDictionary dictionary];
        for (uint32_t i = 0; i < count; ++i) {
            if (!CGDisplayIsBuiltin(ids[i])) continue;
            if (result[@"width"]) return 1;
            CGDisplayModeRef mode = CGDisplayCopyDisplayMode(ids[i]);
            if (!mode) return 1;
            result[@"width"] = @(CGDisplayModeGetPixelWidth(mode));
            result[@"height"] = @(CGDisplayModeGetPixelHeight(mode));
            result[@"hz"] = @(CGDisplayModeGetRefreshRate(mode));
            result[@"encoding"] = CFBridgingRelease(CGDisplayModeCopyPixelEncoding(mode));
            CGDisplayModeRelease(mode);
        }
        id<MTLDevice> device = MTLCreateSystemDefaultDevice();
        if (device) {
            result[@"name"] = device.name;
            result[@"registryID"] = @(device.registryID);
        }
        NSData *data = [NSJSONSerialization dataWithJSONObject:result options:0 error:nil];
        if (!data) return 1;
        [[NSFileHandle fileHandleWithStandardOutput] writeData:data];
    }
    return 0;
}
