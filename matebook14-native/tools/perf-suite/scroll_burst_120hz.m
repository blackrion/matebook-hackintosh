// Render a Retina card feed once, then redraw the full viewport on the GPU.
// All timing is in the CACurrentMediaTime / MTLDrawable presentedTime clock.
#import <Cocoa/Cocoa.h>
#import <QuartzCore/CAMetalLayer.h>
#import <QuartzCore/CATransaction.h>
#import <Metal/Metal.h>
#import <IOSurface/IOSurface.h>
#import <notify.h>
#include <stdatomic.h>
#import <objc/runtime.h>
#import <IOKit/IOKitLib.h>

@protocol ProbeDeviceInit
- (instancetype)initWithAcceleratorPort:(mach_port_t)port;
@end

// Optional probe-only preload. Refuse a fallback device from the installed bundle.
static id<MTLDevice> probeDevice(void) {
  const char *path = getenv("NVMTL_PROBE_BUNDLE");
  if (!path) return MTLCreateSystemDefaultDevice();
  NSBundle *bundle = [NSBundle bundleWithPath:@(path)];
  if (![bundle load]) exit(9);
  io_service_t port = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("NMXAccel"));
  if (!port) exit(11);
  id<ProbeDeviceInit> instance = [[bundle classNamed:@"NVMTLDevice"] alloc];
  id<MTLDevice> device = (id)[instance initWithAcceleratorPort:port];
  IOObjectRelease(port);
  const char *image = device ? class_getImageName([device class]) : NULL;
  fprintf(stderr, "Metal device image %s\n", image ?: "none");
  if (!image || ![[@(image) stringByResolvingSymlinksInPath]
      isEqual:bundle.executablePath.stringByResolvingSymlinksInPath]) exit(10);
  return device;
}

#ifdef NVMTL_PIXEL_PROBE
#define MTLCreateSystemDefaultDevice probeDevice
#include "metal_pixel_regression.m"
#else

// One producer per field. Static storage outlives callbacks arriving after drain.
typedef struct {
  int round, index;
  double origin, target, wake, acquire, acquired, commit, committed;
  double gpuStart, gpuEnd, presented, presentedCallback;
  NSUInteger drawableID;
  IOSurfaceID surfaceID;
  BOOL completed, hasDrawableID;
  atomic_bool gpuReady, presentReady;
} Sample;
static Sample samples[6 * 256];
static atomic_int callbacks;
static atomic_bool firstReady;
static double firstPresented;

static id timestamp(double t) {
  return isfinite(t) ? @(t) : NSNull.null;
}

static id<MTLTexture> feed(id<MTLDevice> device, int w, int h, CGFloat scale) {
  NSBitmapImageRep *bitmap = [[NSBitmapImageRep alloc]
      initWithBitmapDataPlanes:NULL pixelsWide:w pixelsHigh:h bitsPerSample:8
      samplesPerPixel:4 hasAlpha:YES isPlanar:NO colorSpaceName:NSDeviceRGBColorSpace
      bytesPerRow:0 bitsPerPixel:32];
  [NSGraphicsContext saveGraphicsState];
  NSGraphicsContext.currentContext = [NSGraphicsContext graphicsContextWithBitmapImageRep:bitmap];
  NSGradient *sky = [[NSGradient alloc] initWithStartingColor:NSColor.systemIndigoColor
                                                endingColor:NSColor.systemTealColor];
  [sky drawInRect:NSMakeRect(0, 0, w, h) angle:70];
  for (int i = 0; i < h / (150 * scale); ++i) {
    CGFloat y = i * 150 * scale;
    NSRect box = NSMakeRect(24*scale, y+6*scale, w-48*scale, 136*scale);
    NSBezierPath *card = [NSBezierPath bezierPathWithRoundedRect:box
                                                        xRadius:22*scale yRadius:22*scale];
    [[NSColor colorWithWhite:1 alpha:0.19] setFill];
    [card fill];
    [[NSColor colorWithWhite:1 alpha:0.55] setStroke];
    [card stroke];
    for (int j = 0; j < 2; j++) {
      NSString *line = j ? @"120 Hz    /    Retina    •    Meteor Lake" :
          [NSString stringWithFormat:@"Glass collection   %02d", i+1];
      [line drawAtPoint:NSMakePoint(52*scale, y+(j ? 38 : 76)*scale)
         withAttributes:@{NSFontAttributeName:[NSFont systemFontOfSize:(j ? 17 : 30)*scale],
                          NSForegroundColorAttributeName:NSColor.whiteColor}];
    }
  }
  [NSGraphicsContext restoreGraphicsState];
  MTLTextureDescriptor *desc = [MTLTextureDescriptor
      texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm width:w height:h mipmapped:NO];
  id<MTLTexture> texture = [device newTextureWithDescriptor:desc];
  // NSBitmapImageRep defaults to premultiplied RGBA.
  for (int y = 0; y < h; y++) {
    unsigned char *p = bitmap.bitmapData + bitmap.bytesPerRow*y;
    for (int x = 0; x < w; x++, p+=4) {
      unsigned char r = p[0];
      p[0] = p[2];
      p[2] = r;
    }
  }
  [texture replaceRegion:MTLRegionMake2D(0,0,w,h) mipmapLevel:0
               withBytes:bitmap.bitmapData bytesPerRow:bitmap.bytesPerRow];
  return texture;
}

static void pump(double deadline) {
  while (CACurrentMediaTime() < deadline) {
    @autoreleasepool {
      NSEvent *event = [NSApp nextEventMatchingMask:NSEventMaskAny
          untilDate:[NSDate dateWithTimeIntervalSinceNow:deadline-CACurrentMediaTime()]
          inMode:NSDefaultRunLoopMode dequeue:YES];
      if (event) [NSApp sendEvent:event];
      [NSApp updateWindows];
    }
  }
}

int main(int argc, char **argv) {
  double enteredMain = CACurrentMediaTime();
  @autoreleasepool {
    if (argc != 2) return 2;
    id<MTLDevice> candidate = getenv("NVMTL_PROBE_BUNDLE") ? probeDevice() : nil;
    [NSApplication sharedApplication];
    [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];
    [NSApp finishLaunching];
    NSWindow *window = [[NSWindow alloc] initWithContentRect:NSMakeRect(0,0,900,600)
        styleMask:NSWindowStyleMaskTitled backing:NSBackingStoreBuffered defer:NO];
    window.title = @"120 Hz · Scroll burst";
    [window center];
    CGFloat scale = window.backingScaleFactor;
    int w = 900*scale, h = 600*scale;
    CAMetalLayer *layer = [CAMetalLayer layer];
    layer.device = candidate ?: MTLCreateSystemDefaultDevice();
    layer.framebufferOnly = NO;
    layer.contentsScale = scale;
    layer.drawableSize = CGSizeMake(w,h);
    window.contentView.wantsLayer = YES;
    window.contentView.layer = layer;
    [window orderFrontRegardless];
    id<MTLCommandQueue> queue = [layer.device newCommandQueue];
    id<MTLTexture> atlas = feed(layer.device,w,4*h,scale);
    if (!queue || !atlas) return 3;
    void (^draw)(Sample *,int) = ^(Sample *s, int offset) {
      if (s) s->acquire = CACurrentMediaTime();
      id<CAMetalDrawable> drawable = [layer nextDrawable];
      if (s) s->acquired = CACurrentMediaTime();
      if (!drawable) exit(4);
      id<MTLCommandBuffer> cb = [queue commandBuffer];
      id<MTLBlitCommandEncoder> blit = [cb blitCommandEncoder];
      id<MTLTexture> texture = drawable.texture;
      [blit copyFromTexture:atlas sourceSlice:0 sourceLevel:0
          sourceOrigin:MTLOriginMake(0,offset,0) sourceSize:MTLSizeMake(w,h,1)
          toTexture:texture destinationSlice:0 destinationLevel:0
          destinationOrigin:MTLOriginMake(0,0,0)];
      [blit endEncoding];
      if (s) {
        // Keep only scalar metadata. drawableID starts at zero and identifies one draw.
        s->hasDrawableID = [drawable respondsToSelector:@selector(drawableID)];
        if (s->hasDrawableID) s->drawableID = drawable.drawableID;
        IOSurfaceRef surface = [texture respondsToSelector:@selector(iosurface)] ? texture.iosurface : NULL;
        if (surface) s->surfaceID = IOSurfaceGetID(surface);
        [drawable addPresentedHandler:^(id<MTLDrawable> d) {
          s->presentedCallback = CACurrentMediaTime();
          s->presented = d.presentedTime;
          atomic_store_explicit(&s->presentReady, true, memory_order_release);
          atomic_fetch_add(&callbacks, 1);
        }];
        [cb addCompletedHandler:^(id<MTLCommandBuffer> buffer) {
          s->completed = buffer.status == MTLCommandBufferStatusCompleted;
          if (s->completed && [buffer respondsToSelector:@selector(GPUStartTime)] &&
              [buffer respondsToSelector:@selector(GPUEndTime)]) {
            s->gpuStart = buffer.GPUStartTime;
            s->gpuEnd = buffer.GPUEndTime;
          }
          atomic_store_explicit(&s->gpuReady, true, memory_order_release);
          atomic_fetch_add(&callbacks, 1);
        }];
      } else {
        // Measure the initial unscored drawable before the trace handshake.
        [drawable addPresentedHandler:^(id<MTLDrawable> d) {
          firstPresented = d.presentedTime;
          atomic_store_explicit(&firstReady, true, memory_order_release);
        }];
      }
      [cb presentDrawable:drawable];
      if (s) s->commit = CACurrentMediaTime();
      [cb commit];
      if (s) s->committed = CACurrentMediaTime();
    };
    // A drawable discarded during layer creation has presentedTime == 0.
    // Issue another only after the previous callback, never count it as shown.
    int attempts = 0;
    double deadline = CACurrentMediaTime() + 1;
    do {
      atomic_store_explicit(&firstReady, false, memory_order_relaxed);
      ++attempts;
      draw(NULL,0);
      [CATransaction flush];
      while (!atomic_load_explicit(&firstReady, memory_order_acquire)
             && CACurrentMediaTime() < deadline)
        pump(CACurrentMediaTime()+0.001);
      if (!atomic_load_explicit(&firstReady, memory_order_acquire) || firstPresented != 0)
        break;
    } while (attempts < 8 && CACurrentMediaTime() < deadline);
    id first = atomic_load_explicit(&firstReady, memory_order_acquire)
        ? timestamp(firstPresented) : NSNull.null;
    if (!strcmp(argv[1], "--startup")) {
      BOOL shown = first != NSNull.null && [first doubleValue] > enteredMain;
      NSDictionary *metrics = @{@"status":shown ? @"observed" : @"unverified",
          @"attempts":@(attempts), @"main_to_first_presented_ms":shown
              ? @(([first doubleValue]-enteredMain)*1000) : NSNull.null};
      NSData *out = [NSJSONSerialization dataWithJSONObject:metrics options:0 error:nil];
      if (!out) return 7;
      fwrite(out.bytes, 1, out.length, stdout);
      puts("");
      return shown ? 0 : 2;
    }
    int token, changed = 0;
    if (notify_register_check(argv[1], &token)) return 5;
    notify_check(token,&changed);
    if (![@"" writeToFile:@"ready" atomically:YES encoding:NSUTF8StringEncoding error:nil]) return 5;
    double timeout = CACurrentMediaTime()+35;
    while (access("go",F_OK) && CACurrentMediaTime()<timeout) {
      pump(CACurrentMediaTime()+0.02);
      notify_check(token,&changed);
      if (changed) [@"" writeToFile:@"tracing" atomically:YES encoding:NSUTF8StringEncoding error:nil];
    }
    if (access("go",F_OK)) return 6;
    NSUInteger maximumDrawableCount = layer.maximumDrawableCount;
    BOOL displaySyncEnabled = layer.displaySyncEnabled;
    int submitted = 0;
    for (int r=0; r<6; r++) {
      pump(CACurrentMediaTime()+0.25);
      double start = CACurrentMediaTime();
      int last = -1, index = 0;
      while (1) {
        @autoreleasepool {
          double target = start+(last+1)/120.;
          pump(target);
          double wake = CACurrentMediaTime(), t = wake-start;
          if (t >= 2) break;
          last = (int)(120*t);
          if (submitted >= (int)(sizeof samples / sizeof *samples)) return 8;
          Sample *s = &samples[submitted];
          s->round = r;
          s->index = index++;
          s->origin = start;
          s->target = target;
          s->wake = wake;
          draw(s,(int)(1.5*h*(1-cos(M_PI*t))));
          submitted++;
        }
      }
    }
    double end = CACurrentMediaTime()+1;
    while (CACurrentMediaTime()<end) {
      if (atomic_load(&callbacks) == 2*submitted) break;
      pump(CACurrentMediaTime()+0.005);
    }
    NSMutableArray *frames = [NSMutableArray array], *timeline = [NSMutableArray array];
    for (int i = 0; i < submitted; ++i) {
      Sample *s = &samples[i];
      BOOL gpu = atomic_load_explicit(&s->gpuReady, memory_order_acquire);
      BOOL presented = atomic_load_explicit(&s->presentReady, memory_order_acquire);
      if (presented)
        [frames addObject:@[@(s->round),@(s->index),@(s->origin),timestamp(s->presented)]];
      [timeline addObject:@{@"round":@(s->round), @"index":@(s->index),
          @"drawable_id":s->hasDrawableID ? @(s->drawableID) : NSNull.null,
          @"iosurface_id":s->surfaceID ? @(s->surfaceID) : NSNull.null,
          @"presented_callback":presented ? timestamp(s->presentedCallback) : NSNull.null,
          @"origin":@(s->origin), @"target":@(s->target), @"wake":@(s->wake),
          @"acquire":@(s->acquire), @"acquired":@(s->acquired),
          @"commit":@(s->commit), @"committed":@(s->committed),
          @"completed":gpu ? @(s->completed) : NSNull.null,
          @"gpu_start":gpu ? timestamp(s->gpuStart) : NSNull.null,
          @"gpu_end":gpu ? timestamp(s->gpuEnd) : NSNull.null}];
    }
    NSData *data = [NSJSONSerialization dataWithJSONObject:@{@"frames":frames,
        @"maximum_drawable_count":@(maximumDrawableCount), @"display_sync_enabled":@(displaySyncEnabled),
        @"main_entry":@(enteredMain), @"first_presented":first, @"startup_attempts":@(attempts),
        @"submitted":@(submitted),@"scale":@(scale),@"pid":@(getpid()),
        @"clock":@"CACurrentMediaTime",@"timeline":timeline} options:0 error:nil];
    return [data writeToFile:@"frames.json" atomically:YES] ? 0 : 7;
  }
}
#endif
