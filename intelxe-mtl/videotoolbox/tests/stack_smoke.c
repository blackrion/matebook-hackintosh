// SPDX-License-Identifier: MIT
// No GPU needed. Run from the stage with DYLD_LIBRARY_PATH set to that directory.
#include <dlfcn.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <libavcodec/avcodec.h>
#include <libavutil/avutil.h>

#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "stack smoke: %s failed\n", #expr); return 1; } } while (0)

static int local_image(const void *symbol, const char *file) {
    Dl_info image;
    char actual[PATH_MAX], expected[PATH_MAX];
    return symbol && dladdr(symbol, &image) && realpath(image.dli_fname, actual) &&
           realpath(file, expected) && !strcmp(actual, expected);
}

static int plugin(const char *file, const char *symbol) {
    void *handle = dlopen(file, RTLD_LOCAL | RTLD_NOW);
    if (!handle) fprintf(stderr, "%s\n", dlerror());
    return handle && local_image(dlsym(handle, symbol), file);
}

int main(int argc, char **argv) {
    CHECK(argc == 2);
    CHECK(local_image(avcodec_version, "libavcodec.63.dylib"));
    CHECK(local_image(avutil_version, "libavutil.61.dylib"));
    CHECK(plugin("./libintelxeav1dec.dylib", "IntelXeDec_LastStats"));
    CHECK(plugin("./libintelxevenc.dylib", "IntelXeVEnc_Register"));
    CHECK(!strcmp(av_version_info(), "9.0.2"));
    CHECK(!strcmp(avcodec_license(), "LGPL version 2.1 or later"));
    CHECK(!strcmp(avcodec_license(), avutil_license()));
    CHECK(avcodec_version() == LIBAVCODEC_VERSION_INT && avutil_version() == LIBAVUTIL_VERSION_INT);
    CHECK(!!avcodec_find_decoder_by_name("libdav1d") == !strcmp(argv[1], "yes"));
    const char *decoders[] = {"h264", "hevc", "av1", "vp9"};
    for (size_t i = 0; i < sizeof(decoders) / sizeof(*decoders); i++) {
        const AVCodec *dec = avcodec_find_decoder_by_name(decoders[i]);
        CHECK(dec);
        const AVCodecHWConfig *cfg;
        for (int j = 0; (cfg = avcodec_get_hw_config(dec, j)); j++)
            if (cfg->pix_fmt == AV_PIX_FMT_VULKAN) break;
        CHECK(cfg);
    }
    CHECK(avcodec_find_encoder_by_name("h264_vulkan"));
    CHECK(avcodec_find_encoder_by_name("hevc_vulkan"));
    CHECK(avcodec_find_encoder_by_name("av1_vulkan"));
    printf("FFmpeg %s, %s, dav1d=%s, four Vulkan decoders and three encoders\n",
           av_version_info(), avcodec_license(), argv[1]);
    return 0;
}
