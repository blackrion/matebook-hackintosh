#import "common.h"
#import <IOKit/hid/IOHIDManager.h>
#import <IOKit/hid/IOHIDUsageTables.h>
#include <mach/mach_time.h>

static uint64_t ticks[65536];
static unsigned count, rejected;
static void *source;
static uint32_t stream;

// Never mix report IDs or devices. Ignore payloads, including coordinates.
static void input(void *context, IOReturn result, void *sender,
                  IOHIDReportType type, uint32_t reportID, uint8_t *bytes,
                  CFIndex length, uint64_t stamp) {
  if (result || type != kIOHIDReportTypeInput)
    return;
  if (count && (sender != source || reportID != stream))
    return;
  if (!stamp || count == 65536 || (count && stamp <= ticks[count - 1])) {
    rejected++;
    return;
  }
  source = sender;
  stream = reportID;
  ticks[count++] = stamp;
}

static int compare(const void *a, const void *b) {
  double x = *(const double *)a, y = *(const double *)b;
  return (x > y) - (x < y);
}

static NSDictionary *stats(double usPerTick) {
  static double intervals[65536];
  unsigned n = count - 1;
  for (unsigned i = 0; i < n; ++i)
    intervals[i] = (ticks[i + 1] - ticks[i]) * usPerTick;
  qsort(intervals, n, sizeof(double), compare);
  double median = intervals[(n - 1) / 2];
  unsigned gaps = 0;
  for (unsigned i = 0; i < n; ++i)
    gaps += intervals[i] > 1.5 * median;
  // Pauses in human motion also produce gaps. No hardware drop inference.
  return @{@"status": rejected ? @"unverified" : @"observed",
           @"reports": @(count), @"report_id": @(stream), @"rejected": @(rejected),
           @"p50_us": @(median), @"p95_us": @(intervals[(95 * n - 1) / 100]),
           @"p99_us": @(intervals[(99 * n - 1) / 100]), @"max_us": @(intervals[n - 1]),
           @"effective_hz": @(1e6 * n / ((ticks[n] - ticks[0]) * usPerTick)),
           @"gap_threshold_us": @(1.5 * median), @"gap_count": @(gaps)};
}

int main(void) {
  @autoreleasepool {
    if (flag(@"--help")) {
      puts("hid_trackpad_probe [--mouse] [--quick] [--json] [--self-check]\n"
           "Observe first trackpad report stream for 10 s (quick 2 s). "
           "Use --mouse for pointing devices. May require Input Monitoring.");
      return 0;
    }
    if (flag(@"--self-check")) {
      for (unsigned i = 1; i <= 6; ++i)
        input(NULL, 0, NULL, kIOHIDReportTypeInput, 1, NULL, 0, i == 6 ? 8 : i);
      input(NULL, 0, NULL, kIOHIDReportTypeInput, 2, NULL, 0, 9);
      NSDictionary *s = stats(1000);
      emit(@{@"synthetic": s});
      return count != 6 || [s[@"gap_count"] intValue] != 1 ||
             [s[@"p99_us"] intValue] != 3000 || [s[@"p50_us"] intValue] != 1000;
    }
    BOOL mouse = flag(@"--mouse");
    NSDictionary *match = @{
      @kIOHIDDeviceUsagePageKey: @(mouse ? kHIDPage_GenericDesktop : kHIDPage_Digitizer),
      @kIOHIDDeviceUsageKey: @(mouse ? kHIDUsage_GD_Mouse : kHIDUsage_Dig_TouchPad)
    };
    IOHIDManagerRef manager = IOHIDManagerCreate(NULL, 0);
    if (!manager) return 2;
    IOHIDManagerSetDeviceMatching(manager, (__bridge CFDictionaryRef)match);
    IOHIDManagerRegisterInputReportWithTimeStampCallback(manager, input, NULL);
    CFRunLoopRef loop = CFRunLoopGetCurrent();
    IOHIDManagerScheduleWithRunLoop(manager, loop, kCFRunLoopDefaultMode);
    IOReturn rc = IOHIDManagerOpen(manager, 0);
    if (!rc)
      CFRunLoopRunInMode(kCFRunLoopDefaultMode, flag(@"--quick") ? 2 : 10, false);
    IOHIDManagerUnscheduleFromRunLoop(manager, loop, kCFRunLoopDefaultMode);
    IOHIDManagerClose(manager, 0);
    CFRelease(manager);
    if (rc || count < 3) {
      emit(@{@"status": @"unverified", @"open_result": @(rc), @"reports": @(count)});
      return 1;
    }
    mach_timebase_info_data_t tb;
    mach_timebase_info(&tb);
    emit(stats((double)tb.numer / tb.denom / 1000));
    return rejected != 0;
  }
}
