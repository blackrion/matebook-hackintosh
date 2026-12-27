// SPDX-License-Identifier: MIT
// Fixed Stage 2c Annex B input. verify.py validates syntax before this test.
#include <VideoToolbox/VideoToolbox.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "Failed: %s\n", #x); exit(1); } } while (0)
#define VT_OK(x) do { OSStatus err = (x); if (err) { fprintf(stderr, "%s: %d\n", #x, (int)err); exit(1); } } while (0)

static void output(void *ctx, void *ref, OSStatus status, VTDecodeInfoFlags flags,
                   CVImageBufferRef image, CMTime pts, CMTime duration) {
    (void)ref; (void)pts; (void)duration;
    CHECK(!status && !(flags & kVTDecodeInfo_FrameDropped) && image);
    CHECK(CVPixelBufferGetPixelFormatType(image) == kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange);
    CHECK(CVPixelBufferGetPlaneCount(image) == 2);
    VT_OK(CVPixelBufferLockBaseAddress(image, kCVPixelBufferLock_ReadOnly));
    for (size_t p = 0; p < 2; p++) {
        size_t n = 16 >> p, stride = CVPixelBufferGetBytesPerRowOfPlane(image, p);
        const uint8_t *base = CVPixelBufferGetBaseAddressOfPlane(image, p);
        CHECK(base && stride >= 16 && CVPixelBufferGetWidthOfPlane(image, p) == n &&
              CVPixelBufferGetHeightOfPlane(image, p) == n);
        for (size_t y = 0; y < n; y++)
            for (size_t x = 0; x < 16; x++)
                CHECK(base[y * stride + x] == (p ? (x & 1 ? 240 : 90) : 81));
    }
    VT_OK(CVPixelBufferUnlockBaseAddress(image, kCVPixelBufferLock_ReadOnly));
    ++*(unsigned *)ctx;
}

int main(void) {
    uint8_t bytes[412];
    CHECK(fread(bytes, 1, sizeof bytes, stdin) == 411 && feof(stdin) && !ferror(stdin));
    CHECK(!memcmp(bytes, "\0\0\0\1\x67", 5) && !memcmp(bytes+10, "\0\0\0\1\x68", 5)
          && !memcmp(bytes+18, "\0\0\1\x65", 4));
    const uint8_t *sets[] = {bytes+4, bytes+14};
    const size_t sizes[] = {6, 4};
    CMVideoFormatDescriptionRef fmt;
    VT_OK(CMVideoFormatDescriptionCreateFromH264ParameterSets(NULL, 2, sets, sizes, 4, &fmt));
    uint8_t sample[394] = {0, 0, 1, 134}; // big-endian 390
    memcpy(sample+4, bytes+21, 390);
    CMBlockBufferRef block;
    VT_OK(CMBlockBufferCreateWithMemoryBlock(NULL, sample, sizeof sample, kCFAllocatorNull,
          NULL, 0, sizeof sample, 0, &block));
    CMSampleBufferRef sb;
    VT_OK(CMSampleBufferCreateReady(NULL, block, fmt, 1, 0, NULL, 1, (size_t[]){sizeof sample}, &sb));
    const void *key = kVTVideoDecoderSpecification_EnableHardwareAcceleratedVideoDecoder;
    const void *value = kCFBooleanFalse;
    CFDictionaryRef spec = CFDictionaryCreate(NULL, &key, &value, 1, NULL, NULL);
    int32_t format = kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange;
    CFNumberRef number = CFNumberCreate(NULL, kCFNumberSInt32Type, &format);
    key = kCVPixelBufferPixelFormatTypeKey;
    value = number;
    CFDictionaryRef attrs = CFDictionaryCreate(NULL, &key, &value, 1, NULL, NULL);
    unsigned count = 0;
    VTDecompressionOutputCallbackRecord cb = {output, &count};
    VTDecompressionSessionRef session;
    VT_OK(VTDecompressionSessionCreate(NULL, fmt, spec, attrs, &cb, &session));
    CFTypeRef hw = NULL;
    OSStatus property = VTSessionCopyProperty(session, kVTDecompressionPropertyKey_UsingHardwareAcceleratedVideoDecoder,
                                NULL, &hw);
    CHECK(property == kVTPropertyNotSupportedErr || (!property && hw == kCFBooleanFalse));
    printf("VT hardware disabled by request, hardware property status %d\n", (int)property);
    VT_OK(VTDecompressionSessionDecodeFrame(session, sb, 0, NULL, NULL));
    VT_OK(VTDecompressionSessionFinishDelayedFrames(session));
    VT_OK(VTDecompressionSessionWaitForAsynchronousFrames(session));
    VTDecompressionSessionInvalidate(session);
    CHECK(count == 1);
    puts("VT reference 411B -> 420v 16x16 Y 256/256 Cb 64/64 Cr 64/64 PASS");
    if (hw) CFRelease(hw);
    CFRelease(session); CFRelease(attrs); CFRelease(number);
    CFRelease(spec); CFRelease(sb); CFRelease(block); CFRelease(fmt);
    return 0;
}
