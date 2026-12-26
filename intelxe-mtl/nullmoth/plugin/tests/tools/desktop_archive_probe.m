// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Additional trusted inputs for train_desktop.py. This is an offscreen client.
// It neither launches nor injects into the system UI or WindowServer.
#import "common.h"
#import <AppKit/AppKit.h>
#import <CommonCrypto/CommonDigest.h>
#import <CoreImage/CoreImage.h>
#import <dlfcn.h>
#import <mach-o/dyld.h>
#import <objc/runtime.h>

@protocol VisibleReflection
- (NSArray *)arguments;
- (id)returnType;
@end

static void check(BOOL ok, NSString *why) {
    if (!ok) [NSException raise:@"ProbeFailure" format:@"%@", why ?: @"operation failed"];
}

static void systemLibrary(id<MTLDevice> device, BOOL coreUI, NSMutableDictionary *report) {
    NSString *path = coreUI ? @"/System/Library/PrivateFrameworks/CoreUI.framework/Resources/default.metallib"
        : @"/System/Library/PrivateFrameworks/SkyLight.framework/Resources/SkyLightShaders.air64.metallib";
    NSError *err = nil;
    id<MTLLibrary> lib = [device newLibraryWithURL:[NSURL fileURLWithPath:path] error:&err];
    check(lib != nil, err.localizedDescription);
    if (coreUI) {
        // These are visible CI kernels with shared bitcode, not standalone compute pipelines.
        NSMutableDictionary *functions = [NSMutableDictionary new];
        for (NSString *name in @[@"CUISmallBlurKernel", @"CUIShapeEffectBlur1Kernel",
                                 @"CUIOuterShadowKernel", @"CUIInnerGlowKernel"]) {
            id<MTLFunction, VisibleReflection> fn = (id)[lib newFunctionWithName:name
                constantValues:[MTLFunctionConstantValues new] error:&err];
            check(fn && fn.functionType == (MTLFunctionType)4 && [fn respondsToSelector:@selector(arguments)] &&
                  [fn respondsToSelector:@selector(returnType)], err.localizedDescription);
            NSArray *names = [fn.arguments valueForKey:@"name"];
            NSNumber *type = [fn.returnType valueForKey:@"dataType"];
            check(names.count && type.unsignedIntegerValue == MTLDataTypeFloat4, @"invalid CoreUI signature");
            functions[name] = @[names, type];
        }
        report[@"functions"] = functions;
    } else {
        MTLRenderPipelineDescriptor *desc = [MTLRenderPipelineDescriptor new];
        desc.vertexFunction = [lib newFunctionWithName:@"BlurCompositeVertex"];
        desc.fragmentFunction = [lib newFunctionWithName:@"BlurComposite"];
        check(desc.vertexFunction && desc.fragmentFunction, @"missing SkyLight blur");
        report[@"constants"] = @(desc.fragmentFunction.functionConstantsDictionary.count);
        desc.colorAttachments[0].pixelFormat = MTLPixelFormatBGRA8Unorm;
        id<MTLRenderPipelineState> ps = [device newRenderPipelineStateWithDescriptor:desc error:&err];
        check(ps != nil, err.localizedDescription);
    }
}

static void animation(id<MTLDevice> device, NSMutableDictionary *report, double start) {
    [NSApplication sharedApplication];
    enum { N = 128 };
    id<MTLCommandQueue> queue = [device newCommandQueue];
    id<MTLTexture> dst = surfaceTexture(device, N);
    check(queue && dst.iosurface, @"missing queue or surface");
    NSView *host = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, N, N)];
    host.layer = [CALayer layer];
    host.wantsLayer = YES;
    host.layer.frame = host.bounds;
    host.layer.backgroundColor = NSColor.blackColor.CGColor;
    NSVisualEffectView *effect = [[NSVisualEffectView alloc] initWithFrame:host.bounds];
    effect.material = NSVisualEffectMaterialSidebar;
    effect.blendingMode = NSVisualEffectBlendingModeWithinWindow;
    effect.state = NSVisualEffectStateActive;
    effect.wantsLayer = YES;
    [host addSubview:effect];
    [host layoutSubtreeIfNeeded];
    if (effect.layer && !effect.layer.superlayer) [host.layer addSublayer:effect.layer];
    check(effect.layer.superlayer != nil, @"missing material layer");

    CALayer *square = [CALayer layer];
    square.frame = CGRectMake(32, 32, 64, 64);
    square.backgroundColor = NSColor.whiteColor.CGColor;
    square.filters = @[[CIFilter filterWithName:@"CIGaussianBlur" keysAndValues:kCIInputRadiusKey, @5, nil]];
    [host.layer addSublayer:square];
    CARenderer *renderer = [CARenderer rendererWithMTLTexture:dst options:@{kCARendererMetalCommandQueue:queue}];
    check(renderer != nil, @"missing CARenderer");
    renderer.layer = host.layer;
    renderer.bounds = host.bounds;
    double epoch = CACurrentMediaTime();
    CABasicAnimation *move = [CABasicAnimation animationWithKeyPath:@"position.x"];
    move.fromValue = @48;
    move.toValue = @80;
    move.duration = 1;
    move.beginTime = epoch;
    move.timingFunction = [CAMediaTimingFunction functionWithName:kCAMediaTimingFunctionLinear];
    [square addAnimation:move forKey:@"motion"];
    [CATransaction flush];

    NSMutableArray *hashes = [NSMutableArray new], *samples = [NSMutableArray new];
    for (int i = 0; i < 3; ++i) {
        [renderer beginFrameAtTime:epoch + i * 0.25 timeStamp:NULL];
        [renderer addUpdateRect:host.bounds];
        [renderer render];
        [renderer endFrame];
        check(complete([queue commandBuffer]), @"frame failed");
        if (!i) report[@"first_frame_ms"] = @((CACurrentMediaTime() - start) * 1000);
        IOSurfaceRef s = dst.iosurface;
        check(!IOSurfaceLock(s, kIOSurfaceLockReadOnly, NULL), @"surface lock failed");
        uint32_t pixels[N][N];
        for (int y = 0; y < N; ++y)
            memcpy(pixels[y], IOSurfaceGetBaseAddress(s) + y * IOSurfaceGetBytesPerRow(s), sizeof pixels[y]);
        IOSurfaceUnlock(s, kIOSurfaceLockReadOnly, NULL);
        // The left edge advances eight pixels per frame over the sidebar material.
        int edge = 16 + i * 8;
        const uint32_t *line = pixels[N / 2];
        int bg = line[N - 4] & 255, center = line[N / 2] & 255;
        int left = line[edge - 4] & 255, mid = line[edge] & 255, right = line[edge + 4] & 255;
        check(abs((int)(line[0] & 255) - bg) < 2 && bg + 128 < center && center > 230 &&
              mid > 70 && mid < 195 && left < mid && mid < right, @"motion or blur mismatch");
        [samples addObject:@[@(bg), @(left), @(mid), @(right), @(center)]];
        unsigned char hash[CC_SHA256_DIGEST_LENGTH];
        CC_SHA256(pixels, sizeof pixels, hash);
        NSMutableString *hex = [NSMutableString new];
        for (size_t j = 0; j < sizeof hash; ++j) [hex appendFormat:@"%02x", hash[j]];
        [hashes addObject:hex];
    }
    report[@"frames_sha256"] = hashes;
    report[@"levels"] = samples;
}

int main(int argc, char **argv) {
    double start = CACurrentMediaTime();
    @autoreleasepool {
        if (argc != 2) return 2;
        NSString *work = @(argv[1]);
        NSMutableDictionary *report = [@{@"workload":work} mutableCopy];
        @try {
            id<MTLDevice> device = MTLCreateSystemDefaultDevice();
            check(device != nil, @"no device");
            const char *image = class_getImageName(object_getClass(device));
            check(image != NULL, @"no driver image");
            report[@"driver"] = @(image);
            report[@"device"] = device.name;
            if ([work isEqual:@"appblur"]) animation(device, report, start);
            else {
                check([work isEqual:@"coreui"] || [work isEqual:@"skylight"], @"unknown workload");
                systemLibrary(device, [work isEqual:@"coreui"], report);
            }
            report[@"elapsed_ms"] = @((CACurrentMediaTime() - start) * 1000);
            void *handle = dlopen(image, RTLD_NOLOAD | RTLD_LAZY);
            void (*counts)(uint64_t *, uint64_t *, uint64_t *, uint64_t *) =
                handle ? dlsym(handle, "nvmtl_native_bc_counts") : NULL;
            if (counts) {
                uint64_t hits, fallback, texts, isolated;
                counts(&hits, &fallback, &texts, &isolated);
                report[@"air_text_requests"] = @(texts);
                report[@"isolated_decodes"] = @(isolated);
            }
            if (handle) dlclose(handle);
        } @catch (NSException *e) {
            report[@"error"] = e.reason ?: @"exception";
        }
        BOOL mapped = NO;
        for (uint32_t i = 0; i < _dyld_image_count(); ++i) {
            const char *p = _dyld_get_image_name(i);
            const char *slash = p ? strrchr(p, '/') : NULL;
            if (p && !strcmp(slash ? slash + 1 : p, "libLLVM.dylib")) mapped = YES;
        }
        report[@"libLLVM_mapped"] = @(mapped);
        emit(report);
        return report[@"error"] ? 1 : 0;
    }
}
