// Fresh process per case. Never enumerate codecs before the first create.
#include <VideoToolbox/VideoToolbox.h>
#include <stdio.h>
#include <string.h>

extern int IntelXeVEnc_Register(void);

int main(int argc, char **argv) {
    if (argc != 2 || (strcmp(argv[1], "linked") && strcmp(argv[1], "register"))) {
        fprintf(stderr, "usage: %s linked|register\n", argv[0]);
        return 2;
    }
    int reg = !strcmp(argv[1], "register");
    if (reg) printf("registered=%d\n", IntelXeVEnc_Register());
    const void *key = kVTVideoEncoderSpecification_RequireHardwareAcceleratedVideoEncoder;
    const void *value = kCFBooleanTrue;
    CFDictionaryRef spec = CFDictionaryCreate(NULL, &key, &value, 1,
        &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    if (!spec) return 2;
    VTCompressionSessionRef session = NULL;
    OSStatus status = VTCompressionSessionCreate(NULL, 1920, 1080, kCMVideoCodecType_H264,
        spec, NULL, NULL, NULL, NULL, &session);
    CFRelease(spec);
    printf("%s create=%d\n", argv[1], (int)status);
    if (status || !session) return 1;
    CFTypeRef id = NULL, hw = NULL;
    int ok = !VTSessionCopyProperty(session, kVTCompressionPropertyKey_EncoderID, NULL, &id)
        && id && CFEqual(id, CFSTR("io.github.yusufklncc.intelxe.videoencoder.h264"))
        && !VTSessionCopyProperty(session, kVTCompressionPropertyKey_UsingHardwareAcceleratedVideoEncoder, NULL, &hw)
        && hw && CFEqual(hw, kCFBooleanTrue);
    if (id) { CFShow(id); CFRelease(id); }
    if (hw) { CFShow(hw); CFRelease(hw); }
    VTCompressionSessionInvalidate(session);
    CFRelease(session);
    return !ok;
}
