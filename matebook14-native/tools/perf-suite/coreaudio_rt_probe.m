#import "common.h"
#import <CoreAudio/CoreAudio.h>
#include <mach/mach_time.h>
#include <stdatomic.h>
#include <unistd.h>
static uint64_t ticks[65536];
static _Atomic unsigned count, overloads;
static unsigned seconds;
static UInt32 transport;
static OSStatus callback(AudioDeviceID id, const AudioTimeStamp *now,
                         const AudioBufferList *in, const AudioTimeStamp *it,
                         AudioBufferList *out, const AudioTimeStamp *ot,
                         void *ctx) {
  uint64_t stamp = mach_absolute_time();
  unsigned n = atomic_load(&count);
  if (n < 65536) {
    ticks[n] = stamp;
    atomic_store(&count, n + 1);
  }
  for (unsigned i = 0; i < out->mNumberBuffers; i++)
    if (out->mBuffers[i].mData)
      memset(out->mBuffers[i].mData, 0, out->mBuffers[i].mDataByteSize);
  return 0;
}
static OSStatus listener(AudioObjectID id, UInt32 n,
                         const AudioObjectPropertyAddress *a, void *ctx) {
  atomic_fetch_add(&overloads, 1);
  return 0;
}
static int cmp(const void *x, const void *y) {
  double a = *(double *)x, b = *(double *)y;
  return (a > b) - (a < b);
}
static unsigned p99Index(unsigned samples) {
  return (unsigned)ceil(0.99 * samples) - 1;
}
#define CHECK(op)                                                              \
  if ((op) != 0)                                                               \
  return 2
static OSStatus get(AudioObjectID dev, UInt32 sel, void *v, UInt32 size) {
  AudioObjectPropertyAddress addr = {sel, kAudioObjectPropertyScopeGlobal,
                                     kAudioObjectPropertyElementMain};
  return AudioObjectGetPropertyData(dev, &addr, 0, NULL, &size, v);
}
// HAL property changes can be asynchronous. Verify both setup and restoration.
static BOOL configure(AudioDeviceID dev, UInt32 sel, const void *value, UInt32 size) {
  AudioObjectPropertyAddress addr = {sel, kAudioObjectPropertyScopeGlobal,
                                     kAudioObjectPropertyElementMain};
  uint64_t actual = 0;
  if (!get(dev, sel, &actual, size) && !memcmp(&actual, value, size))
    return YES;
  if (AudioObjectSetPropertyData(dev, &addr, 0, NULL, size, value))
    return NO;
  for (unsigned i = 0; i < 50; ++i) {
    usleep(10000);
    if (!get(dev, sel, &actual, size) && !memcmp(&actual, value, size))
      return YES;
  }
  return NO;
}

static int capture(AudioDeviceID dev) {
  AudioDeviceIOProcID proc;
  AudioObjectPropertyAddress addr = {kAudioDeviceProcessorOverload,
                                     kAudioObjectPropertyScopeGlobal,
                                     kAudioObjectPropertyElementMain};
  CHECK(AudioObjectAddPropertyListener(dev, &addr, listener, NULL));
  OSStatus status = AudioDeviceCreateIOProcID(dev, callback, NULL, &proc);
  if (!status) {
    status = AudioDeviceStart(dev, proc);
    if (!status) {
      unsigned remaining = sleep(seconds);
      status = AudioDeviceStop(dev, proc);
      if (remaining)
        status = -1;
    }
    if (AudioDeviceDestroyIOProcID(dev, proc))
      status = -1;
  }
  if (AudioObjectRemovePropertyListener(dev, &addr, listener, NULL) || status)
    return 2;
  return 0;
}

static int summarize(Float64 hz, UInt32 frames, BOOL synthetic) {
  unsigned n = atomic_load(&count);
  if (n < 3 || n == 65536) {
    emit(@{@"status": @"unverified", @"callbacks": @(n)});
    return 1;
  }
  mach_timebase_info_data_t tb;
  mach_timebase_info(&tb);
  double period = 1e6 * frames / hz;
  double span = (ticks[n - 1] - ticks[0]) * (double)tb.numer / tb.denom / 1e9;
  if (!synthetic && span + fmax(0.10, 3 * period / 1e6) < seconds) {
    emit(@{@"status": @"unverified", @"callbacks": @(n), @"span_s": @(span)});
    return 1;
  }
  static double errors[65536], periods[65536];
  unsigned late = 0;
  for (int i = 1; i < n; i++) {
    double dt =
        (ticks[i] - ticks[i - 1]) * (double)tb.numer / tb.denom / 1000;
    periods[i - 1] = dt;
    errors[i - 1] = fabs(dt - period);
    late += dt > period * 1.5;
  }
  qsort(errors, n - 1, sizeof(double), cmp);
  qsort(periods, n - 1, sizeof(double), cmp);
  emit(@{
    @"synthetic": @(synthetic), @"sample_rate": @(hz), @"frames": @(frames),
    @"span_s": @(span), @"transport": @(transport),
    @"built_in": @((BOOL)(transport == kAudioDeviceTransportTypeBuiltIn)),
    @"period_p99_us": @(periods[p99Index(n - 1)]),
    @"period_p999_us": @(periods[(999 * (n - 1) - 1) / 1000]),
    @"max_deviation_us": @(errors[n - 2]),
    @"period_us" : @(period),
    @"cycles" : @(n - 1),
    @"jitter_p99_us" : @(errors[p99Index(n - 1)]),
    @"late" : @(late),
    @"overloads" : @(atomic_load(&overloads))
  });
  return 0;
}

static int measure(AudioDeviceID dev, Float64 hz, UInt32 frames,
                   Float64 rate, UInt32 buffer) {
  const UInt32 sr = kAudioDevicePropertyNominalSampleRate;
  const UInt32 fs = kAudioDevicePropertyBufferFrameSize;
  BOOL changeRate = rate && rate != hz;
  BOOL changeFrames = buffer && buffer != frames;
  int rc = 2;
  Float64 actualRate = 0;
  UInt32 actualFrames = 0;
  if ((!changeRate || configure(dev, sr, &rate, sizeof(rate))) &&
      (!buffer || configure(dev, fs, &buffer, sizeof(buffer))) &&
      !get(dev, sr, &actualRate, sizeof(actualRate)) &&
      !get(dev, fs, &actualFrames, sizeof(actualFrames)) &&
      actualRate == (rate ?: hz) && actualFrames && (!buffer || actualFrames == buffer)) {
    // Keep a bounded, allocation-free real-time callback even for long captures.
    if (seconds * actualRate / actualFrames < 65534)
      rc = capture(dev);
    AudioDeviceID endDevice;
    Float64 endRate;
    UInt32 endFrames;
    if (get(kAudioObjectSystemObject, kAudioHardwarePropertyDefaultOutputDevice,
            &endDevice, sizeof(endDevice)) || endDevice != dev ||
        get(dev, sr, &endRate, sizeof(endRate)) || endRate != actualRate ||
        get(dev, fs, &endFrames, sizeof(endFrames)) || endFrames != actualFrames)
      rc = 2;
  }
  BOOL restored = !changeRate || configure(dev, sr, &hz, sizeof(hz));
  if (changeRate || changeFrames)
    restored &= configure(dev, fs, &frames, sizeof(frames));
  if (!restored || rc) {
    emit(@{@"status": @"unverified", @"restored": @(restored)});
    return 2;
  }
  return summarize(actualRate, actualFrames, NO);
}

int main(void) {
  @autoreleasepool {
    if (flag(@"--help")) {
      puts("coreaudio_rt_probe [--sample-rate 44100|48000] [--frames N] "
           "[--quick | --seconds 1..600] [--json] [--headless-check|--self-check]\n"
           "Explicit settings temporarily change the default output device. "
           "Late means >1.5 periods.");
      return 0;
    }
    NSArray<NSString *> *args = NSProcessInfo.processInfo.arguments;
    Float64 rate = 0;
    UInt32 buffer = 0;
    seconds = flag(@"--quick") ? 2 : 10;
    for (NSUInteger i = 1; i < args.count; ++i) {
      NSString *key = args[i];
      if ([@[@"--quick", @"--json", @"--headless-check", @"--self-check"] containsObject:key])
        continue;
      if (++i == args.count) return 2;
      NSInteger v = args[i].integerValue;
      if (![args[i] isEqualToString:@(v).stringValue]) return 2;
      if ([key isEqualToString:@"--sample-rate"] && (v == 44100 || v == 48000))
        rate = v;
      else if ([key isEqualToString:@"--frames"] && v > 0 && v <= 65536)
        buffer = (UInt32)v;
      else if ([key isEqualToString:@"--seconds"] && v > 0 && v <= 600 && !flag(@"--quick"))
        seconds = (unsigned)v;
      else return 2;
    }
    if (flag(@"--self-check")) {
      if (!rate) rate = 48000;
      if (!buffer) buffer = 128;
      mach_timebase_info_data_t tb;
      mach_timebase_info(&tb);
      for (int i = 0; i <= 1000; ++i)
        ticks[i] = llround((i + (i == 1000)) * 1e9 * buffer / rate * tb.denom / tb.numer);
      atomic_store(&count, 1001);
      return summarize(rate, buffer, YES);
    }
    AudioDeviceID dev;
    Float64 hz;
    UInt32 frames;
    const UInt32 sr = kAudioDevicePropertyNominalSampleRate;
    const UInt32 fs = kAudioDevicePropertyBufferFrameSize;
    CHECK(get(kAudioObjectSystemObject, kAudioHardwarePropertyDefaultOutputDevice, &dev, sizeof(dev)));
    CHECK(get(dev, kAudioDevicePropertyTransportType, &transport, sizeof(transport)));
    CHECK(get(dev, sr, &hz, sizeof(hz)));
    CHECK(get(dev, fs, &frames, sizeof(frames)));
    if (!isfinite(hz) || hz <= 0 || !frames) return 2;
    if (flag(@"--headless-check")) {
      emit(@{@"sample_rate" : @(hz), @"frames" : @(frames)});
      return 0;
    }
    return measure(dev, hz, frames, rate, buffer);
  }
}
