#import "common.h"
#import <CoreImage/CoreImage.h>
int main() {
  @autoreleasepool {
    id<MTLDevice> d = MTLCreateSystemDefaultDevice();
    id<MTLCommandQueue> q = [d newCommandQueue];
    if (!q)
      return 2;
    CIContext *ci =
        [CIContext contextWithMTLDevice:d
                                options:@{
                                  kCIContextWorkingColorSpace : NSNull.null,
                                  kCIContextOutputColorSpace : NSNull.null
                                }];
    NSMutableArray *fail = [NSMutableArray array];
    for (int k = 0; k < 21; k++) {
      @autoreleasepool {
        int mask = k % 7 + 1, r = mask & 1, g = (mask >> 1) & 1, b = mask >> 2;
        int inset = k < 7 ? 0 : mask;
        CGRect patch = CGRectInset(CGRectMake(0, 0, 32, 32), inset, inset);
        id<MTLTexture> t = surfaceTexture(d, 32);
        if (!t)
          return 2;
        IOSurfaceRef s = t.iosurface;
        if (IOSurfaceLock(s, 0, NULL))
          return 2;
        memset(IOSurfaceGetBaseAddress(s), 0, IOSurfaceGetAllocSize(s));
        IOSurfaceUnlock(s, 0, NULL);
        if (k < 14) {
          id<MTLCommandBuffer> cb = [q commandBuffer];
          if (k < 7) {
            MTLRenderPassDescriptor *pass =
                [MTLRenderPassDescriptor renderPassDescriptor];
            pass.colorAttachments[0].texture = t;
            pass.colorAttachments[0].loadAction = MTLLoadActionClear;
            pass.colorAttachments[0].storeAction = MTLStoreActionStore;
            pass.colorAttachments[0].clearColor = MTLClearColorMake(r, g, b, 1);
            [[cb renderCommandEncoderWithDescriptor:pass] endEncoding];
          } else {
            CIImage *im = [CIImage imageWithColor:[CIColor colorWithRed:r
                                                                  green:g
                                                                   blue:b
                                                                  alpha:1]];
            CIImage *black = [CIImage imageWithColor:[CIColor colorWithRed:0
                                                                     green:0
                                                                      blue:0
                                                                     alpha:1]];
            im = [[im imageByCroppingToRect:patch]
                imageByCompositingOverImage:black];
            CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
            [ci render:im
                 toMTLTexture:t
                commandBuffer:cb
                       bounds:CGRectMake(0, 0, 32, 32)
                   colorSpace:cs];
            CGColorSpaceRelease(cs);
          }
          if (!complete(cb))
            return 1;
        } else {
          CARenderer *renderer = [CARenderer
              rendererWithMTLTexture:t
                             options:@{kCARendererMetalCommandQueue : q}];
          CALayer *l = [CALayer layer];
          l.frame = CGRectMake(0, 0, 32, 32);
          CGColorSpaceRef rgb = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
          CGColorRef color = CGColorCreate(rgb, (CGFloat[]){r, g, b, 1});
          CGColorSpaceRelease(rgb);
          CGColorRef black = CGColorCreateGenericGray(0, 1);
          l.backgroundColor = black;
          CGColorRelease(black);
          CALayer *child = [CALayer layer];
          child.frame = patch;
          child.backgroundColor = color;
          [l addSublayer:child];
          CGColorRelease(color);
          renderer.layer = l;
          renderer.bounds = l.bounds;
          [CATransaction flush];
          [renderer beginFrameAtTime:CACurrentMediaTime() timeStamp:NULL];
          [renderer addUpdateRect:l.bounds];
          [renderer render];
          [renderer endFrame];
          if (!complete([q commandBuffer]))
            return 1;
        }
        if (IOSurfaceLock(s, kIOSurfaceLockReadOnly, NULL))
          return 2;
        int bad = 0;
        for (int y = 0; y < 32; y++) {
          unsigned char *p =
              IOSurfaceGetBaseAddress(s) + y * IOSurfaceGetBytesPerRow(s);
          for (int x = 0; x < 32; x++, p += 4) {
            int v =
                (x >= inset && x < 32 - inset && y >= inset && y < 32 - inset)
                    ? 255
                    : 0;
            if (abs(p[0] - v * b) > 1 || abs(p[1] - v * g) > 1 ||
                abs(p[2] - v * r) > 1 || p[3] != 255)
              bad++;
          }
        }
        if (bad)
          [fail addObject:@{
            @"case" : @(k + 1),
            @"bad_pixels" : @(bad),
            @"first" : @(*(uint32_t *)IOSurfaceGetBaseAddress(s))
          }];
        IOSurfaceUnlock(s, kIOSurfaceLockReadOnly, NULL);
      }
    }
    emit(@{
      @"device" : d.name,
      @"passed" : @(21 - fail.count),
      @"failed" : fail
    });
    return fail.count ? 1 : 0;
  }
}
