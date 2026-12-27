// SPDX-License-Identifier: MIT
#pragma once
// Test fixture. Caller supplies REQUIRE.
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

static IOSurfaceRef make_planes(int scale, uint32_t format) {
    REQUIRE(scale == 1 || scale == 2);
    const int y = 4096 * scale, size = y + 4096;
    CFMutableDictionaryRef d = dictionary();
    number(d, kIOSurfaceWidth, 64);
    number(d, kIOSurfaceHeight, 64);
    number(d, kIOSurfacePixelFormat, format);
    number(d, kIOSurfaceAllocSize, size);
    CFMutableArrayRef planes = CFArrayCreateMutable(NULL, 2, &kCFTypeArrayCallBacks);
    REQUIRE(planes);
    for (int i = 0; i < 2; i++) {
        CFMutableDictionaryRef p = dictionary();
        number(p, kIOSurfacePlaneWidth, 64 >> i);
        number(p, kIOSurfacePlaneHeight, 64 >> i);
        number(p, kIOSurfacePlaneBytesPerElement, scale << i);
        number(p, kIOSurfacePlaneBytesPerRow, 64 * scale);
        number(p, kIOSurfacePlaneOffset, i * y);
        number(p, kIOSurfacePlaneSize, y >> i);
        CFArrayAppendValue(planes, p);
        CFRelease(p);
    }
    CFDictionarySetValue(d, kIOSurfacePlaneInfo, planes);
    IOSurfaceRef s = IOSurfaceCreate(d);
    CFRelease(planes);
    CFRelease(d);
    REQUIRE(s && IOSurfaceGetPlaneCount(s) == 2 && IOSurfaceGetAllocSize(s) == (size_t)size);
    REQUIRE(IOSurfaceGetPixelFormat(s) == format);
    return s;
}

static IOSurfaceRef bi_planar(int scale) {
    return make_planes(scale, scale == 2 ? 0x78343230 : 0x34323076); // x420 / 420v
}
