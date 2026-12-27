// A separate AppKit process behind the Metal probe. No user events, captured
// pixels or private content. The process exits on parent pipe closure.
#import <Cocoa/Cocoa.h>
#import <QuartzCore/QuartzCore.h>
#import "display_visibility.h"

static NSWindow *window;
static NSScrollView *scroll;
static CADisplayLink *displayLink;
static NSString *scene;
static DisplayVisibility visibility;
static double start, last, longest, distance;

@interface ScrollDriver : NSObject
- (void)tick:(CADisplayLink *)sender;
@end

@implementation ScrollDriver
- (void)tick:(CADisplayLink *)sender {
  double now = CACurrentMediaTime();
  if (last) longest = fmax(longest, now - last);
  last = now;
  observeWindow(&visibility, window);
  NSClipView *clip = scroll.contentView;
  CGFloat span = NSHeight(scroll.documentView.frame) - NSHeight(clip.bounds);
  CGFloat y = round(span * .5 * (1 - cos(.52 * (now - start))));
  distance += fabs(y - NSMinY(clip.bounds));
  [clip scrollToPoint:NSMakePoint(0, y)];
  [scroll reflectScrolledClipView:clip];
}
@end

static void makeDocument(void) {
  NSRect bounds = window.contentView.bounds;
  scroll = [[NSScrollView alloc] initWithFrame:bounds];
  NSTextView *text = [[NSTextView alloc] initWithFrame:NSMakeRect(
      0, 0, NSWidth(bounds), NSHeight(bounds) * 4)];
  text.textContainerInset = NSMakeSize(20, 24);
  text.editable = NO;
  text.selectable = NO;
  NSMutableString *rows = [NSMutableString string];
  for (unsigned i = 0; i < 130; ++i)
    [rows appendFormat:@"%03u     Notes     —     Project schedule                              "
                       "WindowServer     ·     AppKit     ·     Core Animation       |       Page %u\n",
                       i + 1, i + 1];
  text.string = rows;
  text.font = [NSFont systemFontOfSize:19];
  [text.layoutManager ensureLayoutForTextContainer:text.textContainer];
  scroll.documentView = text;
  scroll.hasVerticalScroller = YES;
  [window.contentView addSubview:scroll];
  if ([scene isEqual:@"material"]) {
    NSVisualEffectView *sidebar = [[NSVisualEffectView alloc] initWithFrame:
        NSMakeRect(0, 0, NSWidth(bounds) * .30, NSHeight(bounds))];
    sidebar.blendingMode = NSVisualEffectBlendingModeWithinWindow;
    sidebar.material = NSVisualEffectMaterialSidebar;
    sidebar.state = NSVisualEffectStateActive;
    [window.contentView addSubview:sidebar];
  }
}

static void finish(void) {
  [displayLink invalidate];
  if (!displayLink) observeWindow(&visibility, window);
  checkDisplay(&visibility, window);
  double end = CACurrentMediaTime();
  NSDictionary *result = @{
    @"scene": scene, @"seconds": @(end - start), @"start_s": @(start), @"end_s": @(end),
    @"visibility": displayEvidence(&visibility),
    @"max_callback_ms": @(longest * 1000), @"distance_pt": @(distance),
    @"width_pt": @(NSWidth(window.frame)), @"height_pt": @(NSHeight(window.frame)),
    @"scale": @(window.backingScaleFactor),
    @"reduce_transparency": @(NSWorkspace.sharedWorkspace.accessibilityDisplayShouldReduceTransparency)
  };
  NSData *json = [NSJSONSerialization dataWithJSONObject:result options:0 error:nil];
  if (!json) exit(4);
  fwrite(json.bytes, 1, json.length, stdout);
  fflush(stdout);
  [NSApp terminate:nil];
}

int main(int argc, const char **argv) {
  @autoreleasepool {
    if (argc != 2) return 2;
    scene = @(argv[1]);
    if (![@[@"plain", @"text", @"scroll", @"material"] containsObject:scene]) return 2;
    [NSApplication sharedApplication];
    [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];
    [NSApp finishLaunching];
    NSScreen *screen = NSScreen.mainScreen;
    if (!screen) return 3;
    window = [[NSWindow alloc] initWithContentRect:screen.frame
        styleMask:NSWindowStyleMaskBorderless backing:NSBackingStoreBuffered defer:NO];
    window.opaque = YES;
    window.hasShadow = NO;
    window.backgroundColor = NSColor.windowBackgroundColor;
    if (![scene isEqual:@"plain"]) makeDocument();
    [window orderFrontRegardless];
    dispatch_source_t input = dispatch_source_create(
        DISPATCH_SOURCE_TYPE_READ, STDIN_FILENO, 0, dispatch_get_main_queue());
    dispatch_source_set_event_handler(input, ^{
      char command;
      if (read(STDIN_FILENO, &command, 1) != 1 || command != 'g' || start) {
        if (start) finish();
        else [NSApp terminate:nil];
        return;
      }
      checkDisplay(&visibility, window);
      start = CACurrentMediaTime();
      if ([scene isEqual:@"scroll"] || [scene isEqual:@"material"]) {
        displayLink = [screen displayLinkWithTarget:[ScrollDriver new] selector:@selector(tick:)];
        displayLink.preferredFrameRateRange = CAFrameRateRangeMake(120, 120, 120);
        [displayLink addToRunLoop:NSRunLoop.mainRunLoop forMode:NSRunLoopCommonModes];
      } else observeWindow(&visibility, window);
      // Receiving a byte in the parent does not imply that the main queue
      // has installed the scene. Acknowledge it before timing the foreground.
      puts("started");
      fflush(stdout);
    });
    dispatch_resume(input);
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, NSEC_PER_SEC / 2), dispatch_get_main_queue(), ^{
      if (!(window.occlusionState & NSWindowOcclusionStateVisible)) exit(3);
      puts("ready");
      fflush(stdout);
    });
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 60 * NSEC_PER_SEC),
                   dispatch_get_main_queue(), ^{ exit(5); });
    [NSApp run];
  }
}
