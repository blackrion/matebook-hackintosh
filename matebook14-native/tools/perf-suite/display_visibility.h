// An AppKit callback can run while the window is hidden or the console locked.
// Count actual visibility separately from callbacks. Do not capture screen data.
#pragma once
#import <AppKit/AppKit.h>
#import <IOKit/IOKitLib.h>

typedef struct {
  CGDirectDisplayID display;
  NSUInteger checks, ready, draws, visible;
  NSInteger maximumHz;
} DisplayVisibility;

// Check the more expensive OS state at the boundaries, not in the timed draw.
static inline void checkDisplay(DisplayVisibility *v, NSWindow *window) {
  NSScreen *screen = window.screen;
  CGDirectDisplayID display = [screen.deviceDescription[@"NSScreenNumber"] unsignedIntValue];
  if (!v->checks) {
    v->display = display;
    v->maximumHz = screen.maximumFramesPerSecond;
  }
  ++v->checks;
  io_registry_entry_t root = IORegistryGetRootEntry(kIOMainPortDefault);
  if (!root) return;
  id locked = CFBridgingRelease(IORegistryEntryCreateCFProperty(
      root, CFSTR("IOConsoleLocked"), kCFAllocatorDefault, 0));
  IOObjectRelease(root);
  if ([locked isEqual:@NO] && display && display == v->display &&
      screen.maximumFramesPerSecond == v->maximumHz &&
      CGDisplayIsActive(display) && !CGDisplayIsAsleep(display))
    ++v->ready;
}

static inline void observeWindow(DisplayVisibility *v, NSWindow *window) {
  ++v->draws;
  if (window.isVisible && (window.occlusionState & NSWindowOcclusionStateVisible))
    ++v->visible;
}

static inline NSDictionary *displayEvidence(const DisplayVisibility *v) {
  return @{@"checks": @(v->checks), @"awake_unlocked": @(v->ready),
           @"draws": @(v->draws), @"visible": @(v->visible),
           @"maximum_hz": @(v->maximumHz)};
}
