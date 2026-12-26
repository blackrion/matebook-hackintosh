// SPDX-License-Identifier: MIT
// Live VT contract. This explicitly registers the IntelXe encoder to isolate
// its behavior. It cannot establish cold discovery by a third-party process.
#include <VideoToolbox/VideoToolbox.h>
#include <dlfcn.h>
#include <stdint.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#define REQUIRE(x) do { if (!(x)) { fprintf(stderr, "line %d: %s\n", __LINE__, #x); goto done; } } while (0)
enum { Width = 640, Height = 368, Frames = 48 };
typedef struct { atomic_int seen[Frames], errors; } Output;

static void collect(void *context, void *token, OSStatus status, VTEncodeInfoFlags flags, CMSampleBufferRef sample) {
    Output *out = context;
    uintptr_t n = (uintptr_t)token - 1;
    if (status || !sample || n >= Frames || (flags & kVTEncodeInfo_FrameDropped) ||
        !CMSampleBufferGetTotalSampleSize(sample) ||
        CMTimeCompare(CMSampleBufferGetPresentationTimeStamp(sample), CMTimeMake(n, 30)) ||
        atomic_exchange(&out->seen[n], 1)) atomic_fetch_add(&out->errors, 1);
}

static OSStatus set_number(VTCompressionSessionRef s, CFStringRef key, int v) {
    CFNumberRef num = CFNumberCreate(NULL, kCFNumberIntType, &v);
    if (!num) return kVTAllocationFailedErr;
    OSStatus status = VTSessionSetProperty(s, key, num);
    CFRelease(num);
    return status;
}

static int read_delay(VTCompressionSessionRef s) {
    CFTypeRef value = NULL;
    int delay = -2;
    if (!VTSessionCopyProperty(s, kVTCompressionPropertyKey_MaxFrameDelayCount, NULL, &value) &&
        value && CFGetTypeID(value) == CFNumberGetTypeID()) CFNumberGetValue(value, kCFNumberIntType, &delay);
    if (value) CFRelease(value);
    return delay;
}

static int measure(CMVideoCodecType codec, int limit, int unknown_rate) {
    const void *key = kVTVideoEncoderSpecification_RequireHardwareAcceleratedVideoEncoder, *yes = kCFBooleanTrue;
    CFDictionaryRef spec = CFDictionaryCreate(NULL, &key, &yes, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    VTCompressionSessionRef session = NULL;
    CVPixelBufferRef image = NULL;
    CFTypeRef encoder = NULL;
    char name[256] = {0};
    Output out = {0};
    int success = 0, oldest = 0, max_lag = 0, missed = 0;
    REQUIRE(spec && !VTCompressionSessionCreate(NULL, Width, Height, codec, spec, NULL, NULL, collect, &out, &session));
    REQUIRE(!VTSessionCopyProperty(session, kVTCompressionPropertyKey_EncoderID, NULL, &encoder));
    REQUIRE(encoder && CFGetTypeID(encoder) == CFStringGetTypeID() &&
            CFStringGetCString(encoder, name, sizeof name, kCFStringEncodingUTF8) && strstr(name, ".intelxe.videoencoder."));
    REQUIRE(!set_number(session, kVTCompressionPropertyKey_AverageBitRate, 1800000));
    if (!unknown_rate) REQUIRE(!set_number(session, kVTCompressionPropertyKey_ExpectedFrameRate, 30));
    REQUIRE(read_delay(session) == kVTUnlimitedFrameDelayCount);
    REQUIRE(!set_number(session, kVTCompressionPropertyKey_MaxFrameDelayCount, limit));
    REQUIRE(set_number(session, kVTCompressionPropertyKey_MaxFrameDelayCount, -2) != noErr);
    REQUIRE(read_delay(session) == limit);
    REQUIRE(!VTCompressionSessionPrepareToEncodeFrames(session));
    CVPixelBufferPoolRef pool = VTCompressionSessionGetPixelBufferPool(session);
    REQUIRE(pool);
    for (int i = 0; i < Frames; ++i) {
        REQUIRE(!CVPixelBufferPoolCreatePixelBuffer(NULL, pool, &image));
        OSType format = CVPixelBufferGetPixelFormatType(image);
        REQUIRE((format == '420v' || format == '420f') && CVPixelBufferGetPlaneCount(image) == 2 &&
                CVPixelBufferGetWidth(image) == Width && CVPixelBufferGetHeight(image) == Height);
        REQUIRE(!CVPixelBufferLockBaseAddress(image, 0));
        for (int p = 0; p < 2; ++p) {
            uint8_t *base = CVPixelBufferGetBaseAddressOfPlane(image, p);
            size_t pitch = CVPixelBufferGetBytesPerRowOfPlane(image, p);
            for (size_t y = 0; y < CVPixelBufferGetHeightOfPlane(image, p); ++y)
                memset(base + y * pitch, p ? 128 : 32 + (i * 5 + y) % 190, Width);
        }
        REQUIRE(!CVPixelBufferUnlockBaseAddress(image, 0));
        REQUIRE(!VTCompressionSessionEncodeFrame(session, image, CMTimeMake(i, 30),
                unknown_rate ? kCMTimeInvalid : CMTimeMake(1, 30), NULL, (void *)(uintptr_t)(i + 1), NULL));
        // Pending count alone misses a reordered frame overtaken by later ones.
        while (oldest <= i && atomic_load(&out.seen[oldest])) ++oldest;
        int lag = i + 1 - oldest;
        if (lag > max_lag) max_lag = lag;
        if (limit >= 0 && lag > limit) ++missed;
        CVPixelBufferRelease(image);
        image = NULL;
    }
    REQUIRE(!VTCompressionSessionCompleteFrames(session, kCMTimeInvalid));
    for (int i = 0; i < Frames; ++i) REQUIRE(atomic_load(&out.seen[i]));
    REQUIRE(!atomic_load(&out.errors) && !missed);
    success = 1;
done:
    if (image) CVPixelBufferRelease(image);
    if (session) { VTCompressionSessionInvalidate(session); CFRelease(session); }
    if (encoder) CFRelease(encoder);
    if (spec) CFRelease(spec);
    printf("%s delay=%d unknown_rate=%d max_lag=%d missed=%d %s\n", name, limit, unknown_rate,
           max_lag, missed, success ? "PASS" : "FAIL");
    return success;
}

int main(int argc, char **argv) {
    if (argc > 2) return 2;
    const char *path = argc == 2 ? argv[1] : "/Library/GPUBundles/nvmtl/libintelxevenc.dylib";
    void *lib = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (!lib) { fprintf(stderr, "%s\n", dlerror()); return 2; }
    int (*reg)(void) = dlsym(lib, "IntelXeVEnc_Register");
    if (!reg || reg() < 1) return 2;
    const CMVideoCodecType formats[] = {'avc1', 'hvc1', 'av01'};
    const int limits[] = {kVTUnlimitedFrameDelayCount, 0, 1, 2, 6, 15};
    for (unsigned i = 0; i < sizeof formats / sizeof *formats; ++i) {
        for (unsigned j = 0; j < sizeof limits / sizeof *limits; ++j)
            if (!measure(formats[i], limits[j], 0)) return 1;
        if (!measure(formats[i], 0, 1)) return 1;
    }
    return 0;
}
