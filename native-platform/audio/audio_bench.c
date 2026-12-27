// SPDX-License-Identifier: MIT
#include <CoreAudio/CoreAudio.h>
#include <CoreAudio/HostTime.h>
#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

typedef AudioObjectPropertyAddress Address;
#define GLOBAL kAudioObjectPropertyScopeGlobal

typedef struct {
    atomic_uint events;
    OSStatus listener, clock_status;
    double hz;
    AudioTimeStamp first, last;
    unsigned samples;
    int running;
} Observation;

static int get(AudioObjectID id, UInt32 key, UInt32 scope, void *out, UInt32 bytes) {
    Address a = {key, scope, kAudioObjectPropertyElementMain};
    UInt32 size = bytes;
    return !AudioObjectGetPropertyData(id, &a, 0, NULL, &size, out) && size == bytes;
}

static void frames(AudioObjectID id, UInt32 key, UInt32 scope) {
    UInt32 value;
    if (get(id, key, scope, &value, sizeof value)) printf("%u", value);
    else printf("null");
}

static void ranges(AudioDeviceID id, UInt32 key) {
    Address a = {key, GLOBAL, kAudioObjectPropertyElementMain};
    UInt32 size;
    if (AudioObjectGetPropertyDataSize(id, &a, 0, NULL, &size) ||
        !size || size > 65536 || size % sizeof(AudioValueRange)) {
        printf("null");
        return;
    }
    AudioValueRange *values = malloc(size);
    size_t count = size / sizeof *values;
    int valid = values && get(id, key, GLOBAL, values, size);
    for (size_t i = 0; valid && i < count; ++i)
        valid = isfinite(values[i].mMinimum) && isfinite(values[i].mMaximum) &&
                values[i].mMinimum >= 0 && values[i].mMinimum <= values[i].mMaximum;
    if (valid) {
        putchar('[');
        for (size_t i = 0; i < count; ++i)
            printf("%s{\"minimum\":%.17g,\"maximum\":%.17g}", i ? "," : "",
                   values[i].mMinimum, values[i].mMaximum);
        putchar(']');
    } else printf("null");
    free(values);
}

static void direction(AudioDeviceID id, UInt32 scope) {
    Address a = {kAudioDevicePropertyStreams, scope, kAudioObjectPropertyElementMain};
    UInt32 size;
    printf("{\"safety_frames\":");
    frames(id, kAudioDevicePropertySafetyOffset, scope);
    printf(",\"latency_frames\":");
    frames(id, kAudioDevicePropertyLatency, scope);
    printf(",\"stream_latency_frames\":");
    if (AudioObjectGetPropertyDataSize(id, &a, 0, NULL, &size)) {
        printf("null}");
        return;
    }
    AudioStreamID *streams = malloc(size);
    if (size && (!streams || !get(id, a.mSelector, scope, streams, size))) {
        printf("null}");
    } else {
        printf("[");
        for (size_t i = 0; i < size / sizeof *streams; i++) {
            if (i) printf(",");
            frames(streams[i], kAudioStreamPropertyLatency, GLOBAL);
        }
        printf("]}");
    }
    free(streams);
}

static void name_json(AudioDeviceID id) {
    CFStringRef name = NULL;
    if (!get(id, kAudioObjectPropertyName, GLOBAL, &name, sizeof name) || !name) {
        printf("null");
        return;
    }
    putchar('"');
    for (CFIndex i = 0; i < CFStringGetLength(name); i++) {
        unsigned c = CFStringGetCharacterAtIndex(name, i);
        if (c < 32 || c >= 127 || c == '"' || c == '\\') printf("\\u%04x", c);
        else putchar(c);
    }
    putchar('"');
    CFRelease(name);
}

static OSStatus overload(AudioObjectID id, UInt32 n, const Address *a, void *context) {
    (void)id;
    for (UInt32 i = 0; i < n; i++)
        if (a[i].mSelector == kAudioDeviceProcessorOverload)
            atomic_fetch_add_explicit((atomic_uint *)context, 1, memory_order_relaxed);
    return noErr;
}

static void sample(AudioDeviceID id, Observation *o) {
    UInt32 active;
    UInt32 flags = kAudioTimeStampSampleTimeValid | kAudioTimeStampHostTimeValid;
    AudioTimeStamp t = {.mFlags = flags};
    o->running = get(id, kAudioDevicePropertyDeviceIsRunningSomewhere, GLOBAL,
                     &active, sizeof active) ? (int)active : -1;
    if (o->running == 1) o->clock_status = AudioDeviceGetCurrentTime(id, &t);
    if (o->running != 1 || o->clock_status ||
        (t.mFlags & flags) != flags || !isfinite(t.mSampleTime)) {
        o->samples = 0;
        return;
    }
    if (o->samples && (t.mHostTime < o->last.mHostTime || t.mSampleTime < o->last.mSampleTime))
        o->samples = 0;
    if (!o->samples) o->first = t;
    o->last = t;
    o->samples++;
}

static void report(AudioDeviceID id, Observation *o) {
    printf("{\"id\":%u,\"name\":", id);
    name_json(id);
    printf(",\"sample_hz\":");
    if (o->hz > 0) printf("%.9g", o->hz);
    else printf("null");
    printf(",\"buffer_frames\":");
    frames(id, kAudioDevicePropertyBufferFrameSize, GLOBAL);
    printf(",\"buffer_ranges_frames\":");
    ranges(id, kAudioDevicePropertyBufferFrameSizeRange);
    printf(",\"sample_ranges_hz\":");
    ranges(id, kAudioDevicePropertyAvailableNominalSampleRates);
    printf(",\"input\":");
    direction(id, kAudioDevicePropertyScopeInput);
    printf(",\"output\":");
    direction(id, kAudioDevicePropertyScopeOutput);
    printf(",\"listener_status\":%d,\"overload_events\":", (int)o->listener);
    if (o->listener) printf("null");
    else printf("%u", atomic_load(&o->events));
    printf(",\"running_any\":");
    if (o->running < 0) printf("null");
    else printf("%d", o->running);
    printf(",\"clock_status\":");
    if (o->running == 1) printf("%d", (int)o->clock_status);
    else printf("null");
    double seconds = AudioConvertHostTimeToNanos(o->last.mHostTime - o->first.mHostTime) / 1e9;
    double delta = o->last.mSampleTime - o->first.mSampleTime;
    printf(",\"clock_samples\":%u,\"clock_seconds\":%.9f,\"drift_ppm\":",
           o->samples, o->samples ? seconds : 0);
    double final_hz;
    if (o->samples >= 2 && seconds > 0 && delta > 0 && o->hz > 0 &&
        get(id, kAudioDevicePropertyNominalSampleRate, GLOBAL, &final_hz, sizeof final_hz)
        && final_hz == o->hz && isfinite(delta / seconds / o->hz * 1e6))
        printf("%.6f", (delta / seconds / o->hz - 1) * 1e6);
    else printf("null");
    printf("}");
}

int main(void) {
    Address list = {kAudioHardwarePropertyDevices, GLOBAL, kAudioObjectPropertyElementMain};
    Address event = {kAudioDeviceProcessorOverload, GLOBAL, kAudioObjectPropertyElementMain};
    UInt32 size;
    if (AudioObjectGetPropertyDataSize(kAudioObjectSystemObject, &list, 0, NULL, &size))
        return 1;
    AudioDeviceID *ids = malloc(size);
    size_t n = size / sizeof *ids;
    // Callback storage survives listener removal until process exit.
    Observation *obs = calloc(n, sizeof *obs);
    if (n && (!ids || !obs || !get(kAudioObjectSystemObject, list.mSelector, GLOBAL, ids, size)))
        return 1;
    for (size_t i = 0; i < n; i++) {
        atomic_init(&obs[i].events, 0);
        obs[i].listener = AudioObjectAddPropertyListener(ids[i], &event, overload, &obs[i].events);
        if (!get(ids[i], kAudioDevicePropertyNominalSampleRate, GLOBAL, &obs[i].hz, sizeof(double))
            || !isfinite(obs[i].hz)) obs[i].hz = 0;
    }
    UInt64 start = AudioGetCurrentHostTime();
    for (;;) {
        for (size_t i = 0; i < n; i++) sample(ids[i], &obs[i]);
        if (AudioConvertHostTimeToNanos(AudioGetCurrentHostTime() - start) >= 3000000000ULL) break;
        nanosleep(&(struct timespec){0, 100000000}, NULL);
    }
    double elapsed = AudioConvertHostTimeToNanos(AudioGetCurrentHostTime() - start) / 1e9;
    for (size_t i = 0; i < n; i++)
        if (!obs[i].listener) AudioObjectRemovePropertyListener(ids[i], &event, overload, &obs[i].events);
    printf("{\"window_s\":%.6f,\"devices\":[", elapsed);
    for (size_t i = 0; i < n; i++) {
        if (i) printf(",");
        report(ids[i], &obs[i]);
    }
    puts("]}");
    free(ids);
    return 0;
}
