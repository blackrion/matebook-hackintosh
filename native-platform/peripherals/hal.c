// SPDX-License-Identifier: MIT
#include <CoreAudio/CoreAudio.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef AudioObjectPropertyAddress Address;
#define GLOBAL kAudioObjectPropertyScopeGlobal

static OSStatus read_value(AudioObjectID id, UInt32 key, UInt32 scope, void *out, UInt32 size) {
    Address a = { key, scope, kAudioObjectPropertyElementMain };
    return AudioObjectGetPropertyData(id, &a, 0, NULL, &size, out);
}

static void frames(AudioDeviceID id, UInt32 key, UInt32 scope) {
    UInt32 value;
    if (read_value(id, key, scope, &value, sizeof value)) printf("\t-");
    else printf("\t%u", value);
}

static OSStatus overload(AudioObjectID id, UInt32 count, const Address *addresses, void *ctx) {
    (void)id;
    for (UInt32 i = 0; i < count; ++i)
        if (addresses[i].mSelector == kAudioDeviceProcessorOverload)
            atomic_fetch_add_explicit((atomic_uint *)ctx, 1, memory_order_relaxed);
    return noErr;
}

int main(void) {
    Address list = { kAudioHardwarePropertyDevices, GLOBAL, kAudioObjectPropertyElementMain };
    Address event = { kAudioDeviceProcessorOverload, GLOBAL, kAudioObjectPropertyElementMain };
    UInt32 size = 0;
    if (AudioObjectGetPropertyDataSize(kAudioObjectSystemObject, &list, 0, NULL, &size) || !size)
        return 1;
    AudioDeviceID *ids = malloc(size);
    if (!ids || AudioObjectGetPropertyData(kAudioObjectSystemObject, &list, 0, NULL, &size, ids))
        return 1;
    size_t n = size / sizeof *ids;
    // Keep callback storage alive through process exit, including in-flight callbacks.
    atomic_uint *events = calloc(n, sizeof *events);
    OSStatus *status = calloc(n, sizeof *status);
    if (!events || !status) return 1;
    for (size_t i = 0; i < n; ++i) {
        atomic_init(&events[i], 0);
        status[i] = AudioObjectAddPropertyListener(ids[i], &event, overload, &events[i]);
    }
    sleep(2);
    puts("id\tname\tnominal_hz\tbuffer\trunning_any\tin_safety\tin_latency\tout_safety\tout_latency\tlistener_status\toverload_events");
    for (size_t i = 0; i < n; ++i) {
        AudioDeviceID id = ids[i];
        if (!status[i]) AudioObjectRemovePropertyListener(id, &event, overload, &events[i]);
        CFStringRef name = NULL;
        char text[1024] = "-";
        if (!read_value(id, kAudioObjectPropertyName, GLOBAL, &name, sizeof name) && name) {
            if (!CFStringGetCString(name, text, sizeof text, kCFStringEncodingUTF8)) strcpy(text, "-");
            CFRelease(name);
        }
        for (char *p = text; *p; ++p) if (strchr("\t\r\n", *p)) *p = ' ';
        printf("%u\t%s", id, text);
        Float64 hz;
        if (read_value(id, kAudioDevicePropertyNominalSampleRate, GLOBAL, &hz, sizeof hz))
            printf("\t-");
        else printf("\t%.2f", hz);
        frames(id, kAudioDevicePropertyBufferFrameSize, GLOBAL);
        frames(id, kAudioDevicePropertyDeviceIsRunningSomewhere, GLOBAL);
        frames(id, kAudioDevicePropertySafetyOffset, kAudioDevicePropertyScopeInput);
        frames(id, kAudioDevicePropertyLatency, kAudioDevicePropertyScopeInput);
        frames(id, kAudioDevicePropertySafetyOffset, kAudioDevicePropertyScopeOutput);
        frames(id, kAudioDevicePropertyLatency, kAudioDevicePropertyScopeOutput);
        printf("\t%d", (int)status[i]);
        if (status[i]) puts("\t-");
        else printf("\t%u\n", atomic_load(&events[i]));
    }
    return 0;
}
