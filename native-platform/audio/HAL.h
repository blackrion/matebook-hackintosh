// SPDX-License-Identifier: MIT
#pragma once
#include <CoreAudio/CoreAudio.h>
#include <stdatomic.h>
#include <stdlib.h>

typedef AudioObjectPropertyAddress Address;
#define GLOBAL kAudioObjectPropertyScopeGlobal

static int get(AudioObjectID id, UInt32 key, UInt32 scope, void *out, UInt32 bytes) {
    Address a = {key, scope, kAudioObjectPropertyElementMain};
    UInt32 size = bytes;
    return !AudioObjectGetPropertyData(id, &a, 0, NULL, &size, out) && size == bytes;
}

// Reject a partial list if a device was connected or removed between HAL calls.
static int copyAudioDevices(AudioDeviceID **ids, size_t *count) {
    Address list = {kAudioHardwarePropertyDevices, GLOBAL, kAudioObjectPropertyElementMain};
    UInt32 size;
    if (AudioObjectGetPropertyDataSize(kAudioObjectSystemObject, &list, 0, NULL, &size) ||
        size % sizeof(AudioDeviceID)) return 0;
    AudioDeviceID *devices = size ? malloc(size) : NULL;
    if (size && (!devices || !get(kAudioObjectSystemObject, list.mSelector, GLOBAL, devices, size))) {
        free(devices);
        return 0;
    }
    *ids = devices;
    *count = size / sizeof *devices;
    return 1;
}

static OSStatus overload(AudioObjectID id, UInt32 n, const Address *a, void *context) {
    (void)id;
    for (UInt32 i = 0; i < n; i++)
        if (a[i].mSelector == kAudioDeviceProcessorOverload)
            atomic_fetch_add_explicit((atomic_uint *)context, 1, memory_order_relaxed);
    return noErr;
}
