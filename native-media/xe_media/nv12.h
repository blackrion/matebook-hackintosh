// SPDX-License-Identifier: MIT
#pragma once
// Test fixture. Caller supplies REQUIRE, SIZE and Y_SIZE.
static void number(CFMutableDictionaryRef d, CFStringRef key, int value) {
    CFNumberRef n = CFNumberCreate(NULL, kCFNumberIntType, &value);
    REQUIRE(n);
    CFDictionarySetValue(d, key, n);
    CFRelease(n);
}

static CFMutableDictionaryRef dictionary(void) {
    CFMutableDictionaryRef d = CFDictionaryCreateMutable(NULL, 0,
        &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    REQUIRE(d);
    return d;
}

static IOSurfaceRef nv12(void) {
    CFMutableDictionaryRef d = dictionary();
    number(d, kIOSurfaceWidth, 64);
    number(d, kIOSurfaceHeight, 64);
    number(d, kIOSurfacePixelFormat, 0x34323076); // 420v
    number(d, kIOSurfaceAllocSize, SIZE);
    CFMutableArrayRef planes = CFArrayCreateMutable(NULL, 2, &kCFTypeArrayCallBacks);
    REQUIRE(planes);
    for (int i = 0; i < 2; i++) {
        CFMutableDictionaryRef p = dictionary();
        number(p, kIOSurfacePlaneWidth, 64 >> i);
        number(p, kIOSurfacePlaneHeight, 64 >> i);
        number(p, kIOSurfacePlaneBytesPerElement, 1 << i);
        number(p, kIOSurfacePlaneBytesPerRow, 64);
        number(p, kIOSurfacePlaneOffset, i * Y_SIZE);
        number(p, kIOSurfacePlaneSize, Y_SIZE >> i);
        CFArrayAppendValue(planes, p);
        CFRelease(p);
    }
    CFDictionarySetValue(d, kIOSurfacePlaneInfo, planes);
    IOSurfaceRef s = IOSurfaceCreate(d);
    CFRelease(planes);
    CFRelease(d);
    REQUIRE(s && IOSurfaceGetPlaneCount(s) == 2 && IOSurfaceGetAllocSize(s) == SIZE);
    REQUIRE(IOSurfaceGetPixelFormat(s) == 0x34323076);
    return s;
}
