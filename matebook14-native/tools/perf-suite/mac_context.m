#import "common.h"
#import <CoreGraphics/CoreGraphics.h>

int main(void) {
  @autoreleasepool {
    id<MTLDevice> device = MTLCreateSystemDefaultDevice();
    CGDirectDisplayID display = CGMainDisplayID();
    CGDisplayModeRef mode = display ? CGDisplayCopyDisplayMode(display) : NULL;
    NSMutableDictionary *info = [@{
      @"metal" : device.name ?: NSNull.null,
      @"low_power" : @(NSProcessInfo.processInfo.lowPowerModeEnabled),
      @"thermal" : @(NSProcessInfo.processInfo.thermalState)
    } mutableCopy];
    if (mode) {
      info[@"resolution"] = @[@(CGDisplayModeGetPixelWidth(mode)),
                               @(CGDisplayModeGetPixelHeight(mode))];
      double hz = CGDisplayModeGetRefreshRate(mode);
      if (hz > 0)
        info[@"hz"] = @(hz);
      CGDisplayModeRelease(mode);
    }
    emit(info);
  }
}
