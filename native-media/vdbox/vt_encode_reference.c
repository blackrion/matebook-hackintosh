// SPDX-License-Identifier: MIT
// Independent software reference. Never passes a Xe command buffer to VT.
#include <VideoToolbox/VideoToolbox.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "VT encode failed: %s\n", #x); exit(1); } } while (0)

static void encoded(void *opaque, void *ref, OSStatus rc, VTEncodeInfoFlags flags, CMSampleBufferRef sb) {
    (void)ref;
    CHECK(!rc && !(flags & kVTEncodeInfo_FrameDropped) && sb && CMSampleBufferDataIsReady(sb));
    CMSampleBufferRef *result = opaque;
    CHECK(!*result && CMSampleBufferGetNumSamples(sb) == 1 && CMSampleBufferGetTotalSampleSize(sb));
    *result = (CMSampleBufferRef)CFRetain(sb);
}

static void check_encoder(CMVideoCodecType codec, const char *name, CVPixelBufferRef image) {
    const void *keys[] = {kVTVideoEncoderSpecification_EnableHardwareAcceleratedVideoEncoder,
                          kVTVideoEncoderSpecification_EncoderID};
    const void *values[] = {kCFBooleanFalse, codec == kCMVideoCodecType_H264 ?
        CFSTR("com.apple.videotoolbox.videoencoder.h264") :
        CFSTR("com.apple.videotoolbox.videoencoder.hevc.vcp")};
    CFDictionaryRef spec = CFDictionaryCreate(NULL, keys, values, codec == kCMVideoCodecType_AV1 ? 1 : 2,
        &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CHECK(spec);
    VTCompressionSessionRef session = NULL;
    CMSampleBufferRef sample = NULL;
    OSStatus rc = VTCompressionSessionCreate(NULL, 64, 64, codec, spec, NULL, NULL,
                                            encoded, &sample, &session);
    CFRelease(spec);
    if (rc) {
        fprintf(stderr, "VT %s software encoder creation status %d\n", name, (int)rc);
        CHECK(codec == kCMVideoCodecType_AV1 && rc == kVTCouldNotFindVideoEncoderErr);
        puts("VT AV1 software encode unavailable (-12908)");
        return;
    }
    CFTypeRef hardware = NULL;
    CHECK(!VTCompressionSessionPrepareToEncodeFrames(session));
    rc = VTSessionCopyProperty(session, kVTCompressionPropertyKey_UsingHardwareAcceleratedVideoEncoder,
                                 NULL, &hardware);
    printf("%s hardware property rc=%d false=%d\n", name, (int)rc, hardware == kCFBooleanFalse);
    CHECK((!rc && hardware == kCFBooleanFalse) || rc == kVTPropertyNotSupportedErr);
    if (hardware) CFRelease(hardware);
    CHECK(!VTCompressionSessionEncodeFrame(session, image, kCMTimeZero, CMTimeMake(1, 30),
                                           NULL, NULL, NULL));
    CHECK(!VTCompressionSessionCompleteFrames(session, kCMTimeInvalid) && sample);
    CMFormatDescriptionRef fmt = CMSampleBufferGetFormatDescription(sample);
    CHECK(fmt && CMFormatDescriptionGetMediaSubType(fmt) == codec);
    CMVideoDimensions dimensions = CMVideoFormatDescriptionGetDimensions(fmt);
    CHECK(dimensions.width == 64 && dimensions.height == 64);
    printf("VT %s software encode 64x64 %zu bytes PASS\n", name, CMSampleBufferGetTotalSampleSize(sample));
    CFRelease(sample);
    VTCompressionSessionInvalidate(session);
    CFRelease(session);
}

int main(void) {
    CVPixelBufferRef image;
    CHECK(!CVPixelBufferCreate(NULL, 64, 64, kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange,
                               NULL, &image));
    CHECK(!CVPixelBufferLockBaseAddress(image, 0));
    for (int p = 0; p < 2; p++)
        memset(CVPixelBufferGetBaseAddressOfPlane(image, p), p ? 128 : 81,
               CVPixelBufferGetBytesPerRowOfPlane(image, p) * CVPixelBufferGetHeightOfPlane(image, p));
    CHECK(!CVPixelBufferUnlockBaseAddress(image, 0));
    check_encoder(kCMVideoCodecType_H264, "AVC", image);
    check_encoder(kCMVideoCodecType_HEVC, "HEVC", image);
    check_encoder(kCMVideoCodecType_AV1, "AV1", image);
    CFRelease(image);
}
