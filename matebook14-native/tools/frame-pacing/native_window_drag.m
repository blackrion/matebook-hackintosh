#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#import "../perf-suite/common.h"
#import "../perf-suite/display_visibility.h"
#import <AppKit/AppKit.h>
#import <CoreVideo/CoreVideo.h>
#import <sys/sysctl.h>
static NSDictionary *snapshot(void) {
  NSMutableDictionary *out = [NSMutableDictionary dictionary];
  for (NSString *key in @[
         @"intelxefb_frame_trace_summary", @"intelxefb_tile4_stats",
         @"intelxefb_pacing", @"nmxaccel_present_window",
         @"nmxaccel_present_us", @"nmxaccel_vbl_miss",
         @"intelxe.disp_boost_stats", @"intelxe.surfvram_stats",
         @"intelxe.sensors"
       ]) {
    NSString *name = [@"debug." stringByAppendingString:key];
    size_t size = 65536;
    char bytes[65536] = {};
    if (sysctlbyname(name.UTF8String, bytes, &size, NULL, 0)) {
      out[key] = NSNull.null;
      continue;
    }
    if ([key hasSuffix:@"vbl_miss"] && size <= 8) {
      uint64_t v = 0;
      memcpy(&v, bytes, size);
      out[key] = @(v);
    } else
      out[key] =
          [[NSString alloc] initWithBytes:bytes
                                   length:size - (size && bytes[size - 1] == 0)
                                 encoding:NSUTF8StringEncoding]
              ?: NSNull.null;
  }
  return out;
}
static NSMutableArray *intervals;
static NSWindow *window;
static NSDictionary *before;
static double ordered, start, last, duration;
static NSUInteger previsibleCallbacks;
static BOOL done;
static DisplayVisibility visibility;
static void stopApplication(void) {
  [NSApp stop:nil];
  // stop: takes effect after the next event. Wake the local AppKit loop even
  // when no one is using the keyboard or trackpad.
  [NSApp postEvent:[NSEvent otherEventWithType:NSEventTypeApplicationDefined
      location:NSZeroPoint modifierFlags:0 timestamp:0 windowNumber:0 context:nil
      subtype:0 data1:0 data2:0] atStart:NO];
}
static void tick(void) {
  if (done)
    return;
  // Measure startup separately. Once dragging begins, keep every interval,
  // including any occlusion or stall in the middle of a run.
  if (!start) {
    if (!window.isVisible || !(window.occlusionState & NSWindowOcclusionStateVisible)) {
      ++previsibleCallbacks;
      return;
    }
    checkDisplay(&visibility, window);
    before = snapshot();
    start = CACurrentMediaTime();
  }
  double now = CACurrentMediaTime();
  if (last) {
    [intervals addObject:@((now - last) * 1000)];
    observeWindow(&visibility, window);
  }
  last = now;
  double t = now - start;
  NSRect f = window.screen.visibleFrame;
  [window setFrameOrigin:NSMakePoint(f.origin.x + (f.size.width -
                                                   window.frame.size.width) *
                                                      (.5 + .44 * sin(5 * t)),
                                     f.origin.y + (f.size.height -
                                                   window.frame.size.height) *
                                                      (.5 + .42 * cos(7 * t)))];
  if (t >= duration) {
    done = YES;
    stopApplication();
  }
}
@interface Driver : NSObject
- (void)frame:(CADisplayLink *)sender;
@end
@implementation Driver
- (void)frame:(CADisplayLink *)sender {
  tick();
}
@end
static int pending;
static CVReturn callback(CVDisplayLinkRef link, const CVTimeStamp *a,
                         const CVTimeStamp *b, CVOptionFlags f,
                         CVOptionFlags *g, void *ctx) {
  if (!__atomic_exchange_n(&pending, 1, __ATOMIC_ACQ_REL))
    dispatch_async(dispatch_get_main_queue(), ^{
      __atomic_store_n(&pending, 0, __ATOMIC_RELEASE);
      tick();
    });
  return kCVReturnSuccess;
}
static double low(NSArray *sorted, double fraction) {
  int n = ceil(sorted.count * fraction);
  double sum = 0;
  for (int i = 0; i < n; i++)
    sum += [sorted[sorted.count - 1 - i] doubleValue];
  return 1000 * n / sum;
}
static NSDictionary *stats(NSArray *values) {
  NSArray *s = [values sortedArrayUsingSelector:@selector(compare:)];
  NSMutableDictionary *m = [@{
    @"avg_fps" : @(1000. / [[s valueForKeyPath:@"@avg.self"] doubleValue]),
    @"low1" : @(low(s, .01)),
    @"low0.1" : @(low(s, .001))
  } mutableCopy];
  for (NSNumber *p in @[ @50, @95, @99 ])
    m[[NSString stringWithFormat:@"p%@_ms", p]] =
        s[(int)ceil(s.count * p.doubleValue / 100) - 1];
  for (NSNumber *limit in @[ @10.42, @12.50, @16.67 ]) {
    int n = 0;
    for (NSNumber *x in s)
      n += x.doubleValue > limit.doubleValue;
    m[[NSString stringWithFormat:@"over_%@_pct", limit]] =
        @(100. * n / s.count);
  }
  return m;
}
int main() {
  @autoreleasepool {
    if (flag(@"--headless-check")) {
      NSDictionary *m = stats(@[ @8, @8, @20 ]);
      emit(m);
      return [m[@"p99_ms"] intValue] != 20;
    }
    [NSApplication sharedApplication];
    [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];
    [NSApp finishLaunching];
    NSScreen *screen = NSScreen.mainScreen;
    if (!screen)
      return 2;
    window = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 760, 490)
                                         styleMask:NSWindowStyleMaskTitled
                                           backing:NSBackingStoreBuffered
                                             defer:NO];
    NSVisualEffectView *view =
        [[NSVisualEffectView alloc] initWithFrame:window.contentView.bounds];
    view.blendingMode = NSVisualEffectBlendingModeBehindWindow;
    view.state = NSVisualEffectStateActive;
    view.material = NSVisualEffectMaterialSidebar;
    window.opaque = NO;
    window.backgroundColor = NSColor.clearColor;
    window.contentView = view;
    [window center];
    ordered = CACurrentMediaTime();
    [window orderFrontRegardless];
    intervals = [NSMutableArray array];
    duration = flag(@"--quick") ? 3 : 30;
    BOOL cv = flag(@"--cv");
    CVDisplayLinkRef ref = NULL;
    CADisplayLink *link = nil;
    if (cv) {
      if (CVDisplayLinkCreateWithCGDisplay(
              (CGDirectDisplayID)[screen.deviceDescription
                                      [@"NSScreenNumber"] unsignedIntValue],
              &ref) ||
          CVDisplayLinkSetOutputCallback(ref, callback, NULL) ||
          CVDisplayLinkStart(ref))
        return 2;
    } else {
      link = [screen displayLinkWithTarget:[Driver new]
                                  selector:@selector(frame:)];
      link.preferredFrameRateRange = CAFrameRateRangeMake(120, 120, 120);
      [link addToRunLoop:NSRunLoop.mainRunLoop forMode:NSRunLoopCommonModes];
    }
    // NSRunLoop alone never dispatches this window's occlusion events.
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)((duration + 5) * NSEC_PER_SEC)),
                   dispatch_get_main_queue(), ^{ if (!done) stopApplication(); });
    [NSApp run];
    if (cv) {
      CVDisplayLinkStop(ref);
      CVDisplayLinkRelease(ref);
    } else
      [link invalidate];
    NSDictionary *after = snapshot();
    checkDisplay(&visibility, window);
    [window orderOut:nil];
    if (!done || !intervals.count)
      return 1;
    emit(@{
      @"run_id" : NSUUID.UUID.UUIDString,
      @"schema" : @1,
      @"clock" : cv ? @"CVDisplayLink" : @"CADisplayLink",
      @"quick" : @(flag(@"--quick")),
      @"stimulus" : @"scripted NSWindow movement",
      @"target_hz" : @120,
      @"order_to_visible_tick_ms" : @((start - ordered) * 1000.),
      @"previsible_callbacks" : @(previsibleCallbacks),
      @"visibility" : displayEvidence(&visibility),
      @"before" : before,
      @"after" : after,
      @"interval_ms" : intervals,
      @"metrics" : stats(intervals)
    });
    return 0;
  }
}
