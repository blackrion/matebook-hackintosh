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

static IOSurfaceRef fixture_size(int scale, uint32_t format, int global, int width, int height) {
    REQUIRE(scale == 1 || scale == 2);
    REQUIRE((width == 64 && height == 64) || (width == 1920 && height == 1080));
    const int y = width * height * scale, size = (y + y/2 + 4095) & ~4095;
    CFMutableDictionaryRef d = dictionary();
    // Synthetic patterns only. ID lookup by an unrelated task requires global visibility.
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
    if (global) CFDictionarySetValue(d, kIOSurfaceIsGlobal, kCFBooleanTrue);
#pragma clang diagnostic pop
    number(d, kIOSurfaceWidth, width);
    number(d, kIOSurfaceHeight, height);
    number(d, kIOSurfacePixelFormat, format);
    number(d, kIOSurfaceAllocSize, size);
    CFMutableArrayRef planes = CFArrayCreateMutable(NULL, 2, &kCFTypeArrayCallBacks);
    REQUIRE(planes);
    for (int i = 0; i < 2; i++) {
        CFMutableDictionaryRef p = dictionary();
        number(p, kIOSurfacePlaneWidth, width >> i);
        number(p, kIOSurfacePlaneHeight, height >> i);
        number(p, kIOSurfacePlaneBytesPerElement, scale << i);
        number(p, kIOSurfacePlaneBytesPerRow, width * scale);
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

static IOSurfaceRef fixture_planes(int scale, uint32_t format, int global) {
    return fixture_size(scale, format, global, 64, 64);
}

static IOSurfaceRef make_planes(int scale, uint32_t format) {
    return fixture_planes(scale, format, 0);
}

static inline IOSurfaceRef bi_planar(int scale) {
    return make_planes(scale, scale == 2 ? 0x78343230 : 0x34323076); // x420 / 420v
}
