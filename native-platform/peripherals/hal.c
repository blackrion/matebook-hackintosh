// SPDX-License-Identifier: MIT
#include "../audio/HAL.h"
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static void frames(AudioDeviceID id, UInt32 key, UInt32 scope) {
    UInt32 value;
    if (!get(id, key, scope, &value, sizeof value)) printf("\t-");
    else printf("\t%u", value);
}

int main(void) {
    Address event = {kAudioDeviceProcessorOverload, GLOBAL, kAudioObjectPropertyElementMain};
    AudioDeviceID *ids;
    size_t n;
    if (!copyAudioDevices(&ids, &n) || !n) return 1;
    // Keep callback storage alive through process exit, including in-flight callbacks.
    atomic_uint *events = calloc(n, sizeof *events);
    OSStatus *status = calloc(n, sizeof *status);
    if (!events || !status) {
        free(status);
        free(events);
        free(ids);
        return 1;
    }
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
        if (get(id, kAudioObjectPropertyName, GLOBAL, &name, sizeof name) && name) {
            if (!CFStringGetCString(name, text, sizeof text, kCFStringEncodingUTF8)) strcpy(text, "-");
            CFRelease(name);
        }
        for (char *p = text; *p; ++p) if (strchr("\t\r\n", *p)) *p = ' ';
        printf("%u\t%s", id, text);
        Float64 hz;
        if (!get(id, kAudioDevicePropertyNominalSampleRate, GLOBAL, &hz, sizeof hz))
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
    free(status);
    free(ids);
    return 0;
}
