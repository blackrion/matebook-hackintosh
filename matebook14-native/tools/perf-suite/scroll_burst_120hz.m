// Render a Retina card feed once, then redraw the full viewport on the GPU.
// All timing is in the CACurrentMediaTime / MTLDrawable presentedTime clock.
#import <Cocoa/Cocoa.h>
#import <QuartzCore/CAMetalLayer.h>
#import <Metal/Metal.h>
#import <notify.h>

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
  @autoreleasepool {
    if (argc != 2) return 2;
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
    layer.device = MTLCreateSystemDefaultDevice();
    layer.framebufferOnly = NO;
    layer.contentsScale = scale;
    layer.drawableSize = CGSizeMake(w,h);
    window.contentView.wantsLayer = YES;
    window.contentView.layer = layer;
    [window orderFrontRegardless];
    id<MTLCommandQueue> queue = [layer.device newCommandQueue];
    id<MTLTexture> atlas = feed(layer.device,w,4*h,scale);
    if (!queue || !atlas) return 3;
    NSMutableArray *frames = [NSMutableArray array];
    void (^draw)(int,int,double,int) = ^(int round, int index, double start, int offset) {
      id<CAMetalDrawable> drawable = [layer nextDrawable];
      if (!drawable) exit(4);
      id<MTLCommandBuffer> cb = [queue commandBuffer];
      id<MTLBlitCommandEncoder> blit = [cb blitCommandEncoder];
      [blit copyFromTexture:atlas sourceSlice:0 sourceLevel:0
          sourceOrigin:MTLOriginMake(0,offset,0) sourceSize:MTLSizeMake(w,h,1)
          toTexture:drawable.texture destinationSlice:0 destinationLevel:0
          destinationOrigin:MTLOriginMake(0,0,0)];
      [blit endEncoding];
      if (round >= 0) {
        [drawable addPresentedHandler:^(id<MTLDrawable> d) {
          @synchronized(frames) {
            [frames addObject:@[@(round),@(index),@(start),@(d.presentedTime)]];
          }
        }];
      }
      [cb presentDrawable:drawable];
      [cb commit];
    };
    draw(-1,0,0,0);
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
    int submitted = 0;
    for (int r=0; r<6; r++) {
      pump(CACurrentMediaTime()+0.25);
      double start = CACurrentMediaTime();
      int last = -1, index = 0;
      while (1) {
        @autoreleasepool {
          pump(start+(last+1)/120.);
          double t = CACurrentMediaTime()-start;
          if (t >= 2) break;
          last = (int)(120*t);
          draw(r,index++,start,(int)(1.5*h*(1-cos(M_PI*t))));
          submitted++;
        }
      }
    }
    double end = CACurrentMediaTime()+1;
    while (CACurrentMediaTime()<end) {
      @synchronized(frames) { if (frames.count == submitted) break; }
      pump(CACurrentMediaTime()+0.005);
    }
    @synchronized(frames) {
      NSData *data = [NSJSONSerialization dataWithJSONObject:@{@"frames":frames,
          @"submitted":@(submitted),@"scale":@(scale)} options:0 error:nil];
      return [data writeToFile:@"frames.json" atomically:YES] ? 0 : 7;
    }
  }
}
