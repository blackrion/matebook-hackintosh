// SPDX-License-Identifier: MIT
#include "av1_frame.h"
#include <VideoToolbox/VideoToolbox.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "Failed: %s\n", #x); exit(1); } } while (0)
#define VT_OK(x) do { OSStatus err = (x); if (err) { fprintf(stderr, "%s: %d\n", #x, (int)err); exit(1); } } while (0)

static bool ten, av1_ten;
static unsigned width = 16, luma = 81, cb_value = 90;

static void output(void *ctx, void *ref, OSStatus status, VTDecodeInfoFlags flags,
                   CVImageBufferRef image, CMTime pts, CMTime duration) {
    if (ref) {
        CHECK(!image && status == kVTVideoDecoderBadDataErr);
        *(OSStatus *)ref = status;
        return;
    }
    (void)pts; (void)duration;
    CHECK(!status && !(flags & kVTDecodeInfo_FrameDropped) && image);
    CHECK(CVPixelBufferGetPixelFormatType(image) == (ten ? kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange : kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange));
    CHECK(CVPixelBufferGetPlaneCount(image) == 2);
    VT_OK(CVPixelBufferLockBaseAddress(image, kCVPixelBufferLock_ReadOnly));
    for (size_t p = 0; p < 2; p++) {
        size_t n = width >> p, stride = CVPixelBufferGetBytesPerRowOfPlane(image, p);
        const uint8_t *base = CVPixelBufferGetBaseAddressOfPlane(image, p);
        CHECK(base && stride >= width*(ten ? 2 : 1) && CVPixelBufferGetWidthOfPlane(image, p) == n &&
              CVPixelBufferGetHeightOfPlane(image, p) == n);
        for (size_t y = 0; y < n; y++)
            for (size_t x = 0; x < width; x++) {
                unsigned sample = ten ? ((const uint16_t *)(base+y*stride))[x] : base[y*stride+x];
                // Full-range gray 512 maps to limited Y=round(64+876*512/1023).
                unsigned expected = av1_ten ? (p ? 512u : 502u)*64 :
                    (p ? (x & 1 ? 240 : cb_value) : luma)*(ten ? 256 : 1);
                if (sample != expected) {
                    fprintf(stderr, "plane %zu (%zu,%zu) got %u\n", p, x, y, sample);
                    exit(1);
                }
            }
    }
    VT_OK(CVPixelBufferUnlockBaseAddress(image, kCVPixelBufferLock_ReadOnly));
    ++*(unsigned *)ctx;
}

int main(int argc, char **argv) {
    av1_ten = argc == 2 && !strcmp(argv[1], "av1-ten");
    bool av1 = av1_ten || (argc == 2 && !strcmp(argv[1], "av1"));
    ten = av1_ten || (argc == 2 && !strcmp(argv[1], "main10"));
    CHECK(ten || av1 || argc == 1 || (argc == 2 && !strcmp(argv[1], "hevc")));
    uint8_t bytes[7768];
    size_t n = av1 ? (ten ? sizeof av1_ten_obu : sizeof av1_obu) : fread(bytes, 1, sizeof bytes, stdin);
    if (av1) memcpy(bytes, ten ? av1_ten_obu : av1_obu, n);
    else CHECK(feof(stdin) && !ferror(stdin));
    CMVideoFormatDescriptionRef fmt;
    size_t offset;
    if (av1) {
        width = 64;
        offset = 0;
        luma = 82;
        cb_value = 91;
        const uint8_t config[] = {0x81, 0, ten ? 0x4c : 0x0c, 0};
        CFDataRef data = CFDataCreate(NULL, config, sizeof config);
        const void *key = CFSTR("av1C"), *value = data;
        CFDictionaryRef atoms = CFDictionaryCreate(NULL, &key, &value, 1,
            &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
        key = kCMFormatDescriptionExtension_SampleDescriptionExtensionAtoms;
        value = atoms;
        CFDictionaryRef ext = CFDictionaryCreate(NULL, &key, &value, 1,
            &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
        VT_OK(CMVideoFormatDescriptionCreate(NULL, kCMVideoCodecType_AV1, 64, 64, ext, &fmt));
        CFRelease(ext); CFRelease(atoms); CFRelease(data);
    } else if (argc == 2) {
        width = 64;
        CHECK(n == (ten ? 7767u : 6231u));
        const uint8_t *sets[] = {bytes+4, bytes+31, bytes+63};
        const size_t sizes[] = {23, 28, 7};
        offset = 74;
        CHECK(!memcmp(bytes, "\0\0\0\1\x40\1", 6) &&
              !memcmp(bytes+27, "\0\0\0\1\x42\1", 6) &&
              !memcmp(bytes+59, "\0\0\0\1\x44\1", 6) &&
              !memcmp(bytes+70, "\0\0\0\1\x26\1", 6));
        VT_OK(CMVideoFormatDescriptionCreateFromHEVCParameterSets(NULL, 3, sets, sizes, 4, NULL, &fmt));
    } else {
        CHECK(n == 411 && !memcmp(bytes, "\0\0\0\1\x67", 5) &&
              !memcmp(bytes+10, "\0\0\0\1\x68", 5) && !memcmp(bytes+18, "\0\0\1\x65", 4));
        const uint8_t *sets[] = {bytes+4, bytes+14};
        const size_t sizes[] = {6, 4};
        offset = 21;
        VT_OK(CMVideoFormatDescriptionCreateFromH264ParameterSets(NULL, 2, sets, sizes, 4, &fmt));
    }
    uint8_t *sample = av1 ? bytes : bytes + offset - 4;
    size_t length = av1 ? n : n - offset + 4;
    uint32_t be = CFSwapInt32HostToBig((uint32_t)(length - 4));
    if (!av1) memcpy(sample, &be, 4);
    CMBlockBufferRef block;
    VT_OK(CMBlockBufferCreateWithMemoryBlock(NULL, sample, length, kCFAllocatorNull,
          NULL, 0, length, 0, &block));
    CMSampleBufferRef sb;
    VT_OK(CMSampleBufferCreateReady(NULL, block, fmt, 1, 0, NULL, 1, (size_t[]){length}, &sb));
    const void *key = kVTVideoDecoderSpecification_EnableHardwareAcceleratedVideoDecoder;
    const void *value = kCFBooleanFalse;
    // 25G342 private software decoder opt-in. Reference process only.
    const void *keys[] = {key, CFSTR("EnableAppleOnlySWAV1")};
    const void *values[] = {value, kCFBooleanTrue};
    CFDictionaryRef spec = CFDictionaryCreate(NULL, keys, values, av1 ? 2 : 1,
            &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    int32_t format = ten ? kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange : kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange;
    CFNumberRef number = CFNumberCreate(NULL, kCFNumberSInt32Type, &format);
    key = kCVPixelBufferPixelFormatTypeKey;
    value = number;
    CFDictionaryRef attrs = CFDictionaryCreate(NULL, &key, &value, 1,
            &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    unsigned count = 0;
    VTDecompressionOutputCallbackRecord cb = {output, &count};
    VTDecompressionSessionRef session;
    VT_OK(VTDecompressionSessionCreate(NULL, fmt, spec, attrs, &cb, &session));
    CFTypeRef hw = NULL;
    OSStatus property = VTSessionCopyProperty(session, kVTDecompressionPropertyKey_UsingHardwareAcceleratedVideoDecoder,
                                NULL, &hw);
    CHECK(property == kVTPropertyNotSupportedErr || (!property && hw == kCFBooleanFalse));
    printf("VT hardware disabled by request, hardware property status %d\n", (int)property);
    if (width == 64) {
        // A truncated access unit with a length exceeding the whole sample.
        // Use a separate block so the valid sample remains immutable.
        uint8_t bad[] = {0, 0, 24, 13, 38, 1};
        if (av1) memcpy(bad, bytes, sizeof bad);
        CMBlockBufferRef truncated;
        CMSampleBufferRef damaged;
        VT_OK(CMBlockBufferCreateWithMemoryBlock(NULL, bad, sizeof bad, kCFAllocatorNull,
              NULL, 0, sizeof bad, 0, &truncated));
        VT_OK(CMSampleBufferCreateReady(NULL, truncated, fmt, 1, 0, NULL, 1,
              (size_t[]){sizeof bad}, &damaged));
        OSStatus error = 0;
        OSStatus rc = VTDecompressionSessionDecodeFrame(session, damaged, 0, &error, NULL);
        VT_OK(VTDecompressionSessionWaitForAsynchronousFrames(session));
        if (!rc) rc = error;
        CHECK(rc == kVTVideoDecoderBadDataErr && !count);
        printf("VT %s truncated sample rejected %d\n", av1 ? "AV1" : "HEVC", (int)rc);
        CFRelease(damaged);
        CFRelease(truncated);
    }
    VT_OK(VTDecompressionSessionDecodeFrame(session, sb, 0, NULL, NULL));
    VT_OK(VTDecompressionSessionFinishDelayedFrames(session));
    VT_OK(VTDecompressionSessionWaitForAsynchronousFrames(session));
    VTDecompressionSessionInvalidate(session);
    CHECK(count == 1);
    if (av1_ten) puts("VT AV1 Main 10-bit x420 6144/6144 samples PASS");
    else if (av1) puts("VT AV1 Main 64x64 420v Y=82 Cb=91 Cr=240 Y 4096/4096 Cb 1024/1024 Cr 1024/1024 PASS");
    else if (ten) puts("VT HEVC Main10 x420 Y 4096/4096 Cb 1024/1024 Cr 1024/1024 PASS");
    else if (width == 64) puts("VT HEVC Main 64x64 Y 4096/4096 Cb 1024/1024 Cr 1024/1024 PASS");
    else puts("VT reference 411B -> 420v 16x16 Y 256/256 Cb 64/64 Cr 64/64 PASS");
    if (hw) CFRelease(hw);
    CFRelease(session); CFRelease(attrs); CFRelease(number);
    CFRelease(spec); CFRelease(sb); CFRelease(block); CFRelease(fmt);
    return 0;
}
