#import "common.h"
#import <CoreAudio/CoreAudio.h>
#include <mach/mach_time.h>
#include <stdatomic.h>
#include <unistd.h>
static uint64_t ticks[65536];
static _Atomic unsigned count, overloads;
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
int main() {
  @autoreleasepool {
    AudioDeviceID dev;
    Float64 hz;
    UInt32 frames;
    AudioDeviceIOProcID proc;
    CHECK(get(kAudioObjectSystemObject,
              kAudioHardwarePropertyDefaultOutputDevice, &dev, sizeof(dev)));
    CHECK(get(dev, kAudioDevicePropertyNominalSampleRate, &hz, sizeof(hz)));
    CHECK(
        get(dev, kAudioDevicePropertyBufferFrameSize, &frames, sizeof(frames)));
    if (!hz || !frames)
      return 2;
    if (flag(@"--headless-check")) {
      emit(@{@"sample_rate" : @(hz), @"frames" : @(frames)});
      return 0;
    }
    AudioObjectPropertyAddress addr = {kAudioDeviceProcessorOverload,
                                       kAudioObjectPropertyScopeGlobal,
                                       kAudioObjectPropertyElementMain};
    CHECK(AudioObjectAddPropertyListener(dev, &addr, listener, NULL));
    OSStatus status = AudioDeviceCreateIOProcID(dev, callback, NULL, &proc);
    if (!status) {
      status = AudioDeviceStart(dev, proc);
      if (!status) {
        unsigned remaining = sleep(flag(@"--quick") ? 2 : 10);
        status = AudioDeviceStop(dev, proc);
        if (remaining)
          status = -1;
      }
      if (AudioDeviceDestroyIOProcID(dev, proc))
        status = -1;
    }
    if (AudioObjectRemovePropertyListener(dev, &addr, listener, NULL) || status)
      return 2;
    unsigned n = atomic_load(&count);
    if (n < 3)
      return 1;
    mach_timebase_info_data_t tb;
    mach_timebase_info(&tb);
    double period = 1e6 * frames / hz;
    static double errors[65536];
    unsigned late = 0;
    for (int i = 1; i < n; i++) {
      double dt =
          (ticks[i] - ticks[i - 1]) * (double)tb.numer / tb.denom / 1000;
      errors[i - 1] = fabs(dt - period);
      late += dt > period * 1.5;
    }
    qsort(errors, n - 1, sizeof(double), cmp);
    emit(@{
      @"period_us" : @(period),
      @"cycles" : @(n - 1),
      @"jitter_p99_us" : @(errors[p99Index(n - 1)]),
      @"late" : @(late),
      @"overloads" : @(atomic_load(&overloads))
    });
    return 0;
  }
}
