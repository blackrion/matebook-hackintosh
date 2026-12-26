// One process, one workload, one GPU completion. See bench_metal_first_frame.py.
#import "common.h"
#import <AppKit/AppKit.h>
#import <CommonCrypto/CommonDigest.h>
#import <CoreImage/CoreImage.h>
#import <MetalPerformanceShaders/MetalPerformanceShaders.h>
#import <dlfcn.h>
#import <mach-o/dyld.h>
#import <objc/runtime.h>

enum { N = 64 };
static NSMutableDictionary *report, *stages, *images;
static uint64_t start, previous;
static uint64_t now(void) { return clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW); }

static void check(BOOL ok, NSString *reason) {
    if (!ok) [NSException raise:@"ProbeFailure" format:@"%@", reason ?: @"operation failed"];
}

// Use exact basenames. An LLVM framework, the translator and libLLVM.dylib
// have different meanings. Retain the first stage and image path even on error.
static void stage(NSString *name) {
    uint64_t end = now();
    stages[name] = @((end - previous) / 1e6);
    if ([name isEqual:@"wait"]) report[@"first_frame_ms"] = @((end - start) / 1e6);
    uint32_t count = _dyld_image_count();
    for (uint32_t i = 0; i < count; ++i) {
        const char *path = _dyld_get_image_name(i);
        if (!path) continue;
        const char *slash = strrchr(path, '/'), *base = slash ? slash + 1 : path;
        if (strcmp(base, "libLLVM.dylib") && strcmp(base, "libnvmtl_translate.dylib")) continue;
        if (!images[@(base)]) images[@(base)] = @{@"stage": name, @"path": @(path)};
    }
    if ([name isEqual:@"wait"]) report[@"libLLVM_at_completion"] = images[@"libLLVM.dylib"] ? @YES : @NO;
    previous = now();
}

static void submit(id<MTLCommandBuffer> cb) {
    check(cb != nil, @"missing command buffer");
    stage(@"encode");
    [cb commit];
    stage(@"commit");
    [cb waitUntilCompleted];
    stage(@"wait");
    check(cb.status == MTLCommandBufferStatusCompleted, cb.error.localizedDescription ?: @"GPU failed");
}

static void digest(const void *bytes, size_t size) {
    unsigned char hash[CC_SHA256_DIGEST_LENGTH];
    CC_SHA256(bytes, (CC_LONG)size, hash);
    NSMutableString *hex = [NSMutableString new];
    for (size_t i = 0; i < sizeof hash; ++i) [hex appendFormat:@"%02x", hash[i]];
    report[@"pixel_sha256"] = hex;
}

static void metal(id<MTLCommandQueue> q, id<MTLTexture> dst) {
    NSString *source = @"#include <metal_stdlib>\nusing namespace metal;\n"
        "vertex float4 full(uint i [[vertex_id]]) {"
        " const float2 p[] = {float2(-1,-1),float2(3,-1),float2(-1,3)};"
        " return float4(p[i],0,1); }"
        "fragment float4 green() { return float4(0,1,0,1); }";
    NSError *error = nil;
    id<MTLLibrary> library = [q.device newLibraryWithSource:source options:nil error:&error];
    check(library != nil, error.localizedDescription);
    stage(@"library");
    MTLRenderPipelineDescriptor *desc = [MTLRenderPipelineDescriptor new];
    desc.vertexFunction = [library newFunctionWithName:@"full"];
    desc.fragmentFunction = [library newFunctionWithName:@"green"];
    check(desc.vertexFunction && desc.fragmentFunction, @"missing MSL functions");
    desc.colorAttachments[0].pixelFormat = dst.pixelFormat;
    stage(@"function");
    id<MTLRenderPipelineState> ps = [q.device newRenderPipelineStateWithDescriptor:desc error:&error];
    check(ps != nil, error.localizedDescription);
    stage(@"pipeline");
    id<MTLCommandBuffer> cb = [q commandBuffer];
    MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor renderPassDescriptor];
    rp.colorAttachments[0].texture = dst;
    rp.colorAttachments[0].loadAction = MTLLoadActionClear;
    rp.colorAttachments[0].storeAction = MTLStoreActionStore;
    id<MTLRenderCommandEncoder> en = [cb renderCommandEncoderWithDescriptor:rp];
    [en setRenderPipelineState:ps];
    [en drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    [en endEncoding];
    submit(cb);
}

// Tahoe's CoreImage kernel consumes four RGB pixels per grid position.
// Exercise the actual packaged function and validate every output byte.
static void systemLibrary(id<MTLCommandQueue> q) {
    NSString *path = @"/System/Library/Frameworks/CoreImage.framework/Resources/default.metallib";
    NSString *name = @"convert_rgb8_to_rgba8_buffer";
    report[@"library"] = path;
    report[@"function"] = name;
    NSError *error = nil;
    id<MTLLibrary> lib = [q.device newLibraryWithURL:[NSURL fileURLWithPath:path] error:&error];
    check(lib != nil, error.localizedDescription);
    stage(@"library");
    id<MTLFunction> fn = [lib newFunctionWithName:name];
    check(fn != nil, @"missing CoreImage conversion kernel");
    stage(@"function");
    id<MTLComputePipelineState> ps = [q.device newComputePipelineStateWithFunction:fn error:&error];
    check(ps != nil, error.localizedDescription);
    stage(@"pipeline");
    uint32_t params[] = {N, N * 3, N * 4};
    id<MTLBuffer> src = [q.device newBufferWithLength:N*N*3 options:MTLResourceStorageModeShared];
    id<MTLBuffer> out = [q.device newBufferWithLength:N*N*4 options:MTLResourceStorageModeShared];
    uint8_t *rgb = src.contents, *rgba = out.contents;
    check(rgb && rgba, @"no conversion buffers");
    for (int i = 0; i < N*N*3; ++i) rgb[i] = (i * 17 + 3) & 255;
    id<MTLCommandBuffer> cb = [q commandBuffer];
    id<MTLComputeCommandEncoder> en = [cb computeCommandEncoder];
    [en setComputePipelineState:ps];
    [en setBytes:params length:sizeof params atIndex:0];
    [en setBuffer:src offset:0 atIndex:1];
    [en setBuffer:out offset:0 atIndex:2];
    [en dispatchThreadgroups:MTLSizeMake(N/4/8, N/8, 1) threadsPerThreadgroup:MTLSizeMake(8, 8, 1)];
    [en endEncoding];
    submit(cb);
    digest(rgba, N*N*4);
    for (int i = 0; i < N*N; ++i)
        check(!memcmp(rgb+3*i, rgba+4*i, 3) && rgba[4*i+3] == 255, @"RGB conversion mismatch");
}

static void coreImage(id<MTLCommandQueue> q, id<MTLTexture> dst) {
    CIContext *ci = [CIContext contextWithMTLCommandQueue:q options:@{
        kCIContextWorkingColorSpace: NSNull.null, kCIContextOutputColorSpace: NSNull.null,
        kCIContextUseSoftwareRenderer: @NO}];
    check(ci != nil, @"no CIContext");
    stage(@"context");
    CIImage *black = [CIImage imageWithColor:CIColor.blackColor];
    CIImage *white = [[CIImage imageWithColor:CIColor.whiteColor] imageByCroppingToRect:CGRectMake(16,16,32,32)];
    CIImage *im = [white imageByCompositingOverImage:black];
    im = [im imageByApplyingFilter:@"CIGaussianBlur" withInputParameters:@{kCIInputRadiusKey:@4}];
    im = [im imageByApplyingFilter:@"CIColorControls" withInputParameters:@{kCIInputContrastKey:@0.75}];
    check(im != nil, @"Core Image filter chain failed");
    stage(@"filters");
    id<MTLCommandBuffer> cb = [q commandBuffer];
    CGColorSpaceRef rgb = CGColorSpaceCreateDeviceRGB();
    [ci render:im toMTLTexture:dst commandBuffer:cb bounds:CGRectMake(0,0,N,N) colorSpace:rgb];
    CGColorSpaceRelease(rgb);
    submit(cb);
}

static void coreAnimation(id<MTLCommandQueue> q, id<MTLTexture> dst) {
    // Offscreen AppKit hierarchy, no display policy or focus changes.
    [NSApplication sharedApplication];
    NSView *view = [[NSView alloc] initWithFrame:NSMakeRect(0,0,N,N)];
    // Host an explicit layer tree without attaching a window.
    view.layer = [CALayer layer];
    view.wantsLayer = YES;
    view.layer.frame = view.bounds;
    view.layer.backgroundColor = NSColor.blackColor.CGColor;
    CALayer *child = [CALayer layer];
    child.frame = CGRectMake(16,16,32,32);
    child.backgroundColor = NSColor.greenColor.CGColor;
    [view.layer addSublayer:child];

    stage(@"appkit");
    CARenderer *renderer = [CARenderer rendererWithMTLTexture:dst options:@{kCARendererMetalCommandQueue:q}];
    check(renderer != nil, @"no CARenderer");
    renderer.layer = view.layer;
    renderer.bounds = view.bounds;
    // Commit the layer tree only after attaching the renderer.
    [CATransaction flush];
    stage(@"renderer");
    [renderer beginFrameAtTime:CACurrentMediaTime() timeStamp:NULL];
    [renderer addUpdateRect:view.bounds];
    [renderer render];
    [renderer endFrame];
    submit([q commandBuffer]);  // fence on CARenderer's queue
}

static void render(NSString *work, id<MTLCommandQueue> q) {
    id<MTLTexture> dst = surfaceTexture(q.device, N);
    check(dst.iosurface != NULL, @"no IOSurface");
    stage(@"target");
    if ([work isEqual:@"metal"]) metal(q, dst);
    else if ([work isEqual:@"coreimage"]) coreImage(q, dst);
    else if ([work isEqual:@"appkit"]) coreAnimation(q, dst);
    else check(NO, @"unknown workload");

    stage(@"post_submit");  // e.g. CARenderer teardown can wait for speculative pipelines
    IOSurfaceRef s = dst.iosurface;
    check(!IOSurfaceLock(s, kIOSurfaceLockReadOnly, NULL), @"IOSurface lock failed");
    uint32_t pixels[N*N];
    for (int y = 0; y < N; ++y)
        memcpy(pixels + N*y, IOSurfaceGetBaseAddress(s) + y * IOSurfaceGetBytesPerRow(s), N*4);
    IOSurfaceUnlock(s, kIOSurfaceLockReadOnly, NULL);
    digest(pixels, sizeof pixels);
    report[@"samples"] = @[@(pixels[0]), @(pixels[32*N+32])];
    if ([work isEqual:@"coreimage"]) {
        int dark = pixels[0]&255, bright = pixels[32*N+32]&255, edge = pixels[32*N+16]&255;
        report[@"levels"] = @[@(dark), @(edge), @(bright)];
        check(dark > 20 && dark < 45 && edge > 100 && edge < 180 && bright > 210 && bright < 235,
              @"blur or contrast mismatch");
    } else {
        for (int y = 0; y < N; ++y) for (int x = 0; x < N; ++x) {
            BOOL green = [work isEqual:@"metal"] || (x >= 16 && x < 48 && y >= 16 && y < 48);
            check(pixels[N*y+x] == (green ? 0xff00ff00u : 0xff000000u), @"unexpected BGRA pixel");
        }
    }
}

static void mpsBlur(id<MTLCommandQueue> q) {
    MTLTextureDescriptor *desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatR8Unorm
        width:N height:N mipmapped:NO];
    desc.storageMode = MTLStorageModeShared;
    desc.usage = MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite;
    id<MTLTexture> src = [q.device newTextureWithDescriptor:desc];
    id<MTLTexture> dst = [q.device newTextureWithDescriptor:desc];
    check(src && dst, @"no MPS textures");
    uint8_t bytes[N*N] = {0};
    int center = 32*N+32;
    bytes[center] = 255;
    MTLRegion region = MTLRegionMake2D(0,0,N,N);
    [src replaceRegion:region mipmapLevel:0 withBytes:bytes bytesPerRow:N];
    MPSImageGaussianBlur *filter = [[MPSImageGaussianBlur alloc] initWithDevice:q.device sigma:1];
    stage(@"filter");
    id<MTLCommandBuffer> cb = [q commandBuffer];
    [filter encodeToCommandBuffer:cb sourceTexture:src destinationTexture:dst];
    submit(cb);
    [dst getBytes:bytes bytesPerRow:N fromRegion:region mipmapLevel:0];
    digest(bytes, sizeof bytes);
    int sum = 0, peak = bytes[center], next = bytes[center+1];
    for (int i = 0; i < N*N; ++i) sum += bytes[i];
    check(peak >= 20 && peak <= 65 && next > 0 && next < peak && sum >= 200 && sum <= 300, @"bad impulse response");
}

static void mpsMatrix(id<MTLCommandQueue> q) {
    float a[] = {1,2,3,4}, b[] = {5,6,7,8}, expected[] = {19,22,43,50};
    MPSMatrixDescriptor *desc = [MPSMatrixDescriptor matrixDescriptorWithRows:2 columns:2
        rowBytes:2*sizeof(float) dataType:MPSDataTypeFloat32];
    MPSMatrix *(^matrix)(float *) = ^(float *p) {
        id<MTLBuffer> buf = [q.device newBufferWithBytes:p length:4*sizeof(float) options:MTLResourceStorageModeShared];
        check(buf != nil, @"no matrix buffer");
        return [[MPSMatrix alloc] initWithBuffer:buf descriptor:desc];
    };
    MPSMatrix *left = matrix(a), *right = matrix(b), *out = matrix(a);
    MPSMatrixMultiplication *mul = [[MPSMatrixMultiplication alloc] initWithDevice:q.device
        resultRows:2 resultColumns:2 interiorColumns:2];
    stage(@"matrix");
    id<MTLCommandBuffer> cb = [q commandBuffer];
    [mul encodeToCommandBuffer:cb leftMatrix:left rightMatrix:right resultMatrix:out];
    submit(cb);
    check(out.data.contents != NULL, @"missing matrix result");
    digest(out.data.contents, sizeof expected);
    check(!memcmp(out.data.contents, expected, sizeof expected), @"matrix product mismatch");
}

static void diagnostics(void) {
    report[@"libLLVM_mapped"] = images[@"libLLVM.dylib"] ? @YES : @NO;
    report[@"libnvmtl_translate_mapped"] = images[@"libnvmtl_translate.dylib"] ? @YES : @NO;
    const char *image = [report[@"driver"] fileSystemRepresentation];
    void *handle = image ? dlopen(image, RTLD_LAZY | RTLD_NOLOAD) : NULL;
    void (*counts)(uint64_t *, uint64_t *, uint64_t *, uint64_t *) =
        handle ? dlsym(handle, "nvmtl_native_bc_counts") : NULL;
    if (counts) {
        uint64_t hits, fallbacks, texts, isolated;
        counts(&hits, &fallbacks, &texts, &isolated);
        report[@"native_hits"] = @(hits);
        report[@"fallbacks"] = @(fallbacks);
        report[@"air_text_requests"] = @(texts);
        report[@"isolated_decodes"] = @(isolated);
    }
    if (handle) dlclose(handle);

    // The driver rate-limits hit counters. Report positive evidence, never
    // infer hits from the presence of a file or an absent LLVM mapping.
    const char *path = getenv("NVMTL_LOG_PATH");
    NSString *log = path ? [NSString stringWithContentsOfFile:@(path) encoding:NSUTF8StringEncoding error:nil] : nil;
    report[@"spvpack_mapped"] = log.length ? @([log containsString:@"spvpack: mapped "]) : NSNull.null;
    report[@"spvpack_hit"] = log.length ? @((BOOL)([log containsString:@"spvpack: hit "] ||
        [log containsString:@"spvpack: specialized hit "])) : NSNull.null;
    report[@"cache_hit"] = log.length ? @((BOOL)([log containsString:@"(cache hit)"] ||
        [log containsString:@"cache: HIT "] || [log containsString:@"cache: hit "] ||
        [log containsString:@"fc spec: HIT "] || [log containsString:@"spvpack: specialized hit "] ||
        [log containsString:@"library index: DISK hit "])) : NSNull.null;
    report[@"specialized_hit"] = log.length ? @([log containsString:@"spvpack: specialized hit "]) : NSNull.null;
    if ([log containsString:@"spvpack: unavailable or rejected"]) report[@"error"] = @"seed rejected";
}

int main(int argc, char **argv) {
    start = previous = now();
    @autoreleasepool {
        if (argc != 2) return 2;
        NSString *work = @(argv[1]);
        stages = [NSMutableDictionary new];
        images = [NSMutableDictionary new];
        report = [@{@"workload":work, @"pid":@(getpid()), @"stages_ms":stages, @"images":images} mutableCopy];
        @try {
            stage(@"start");
            id<MTLDevice> device = MTLCreateSystemDefaultDevice();
            stage(@"device");
            check(device != nil, @"no default Metal device");
            report[@"device"] = device.name;
            const char *image = class_getImageName(object_getClass(device)), *path = getenv("NVMTL_BUNDLE");
            check(image && path, @"launch with hacktion run --plugin");
            NSString *expected = [@(path) stringByAppendingPathComponent:@"Contents/MacOS/NVMTLDriver"];
            report[@"driver"] = @(image);
            check([[@(image) stringByResolvingSymlinksInPath] isEqual:expected.stringByResolvingSymlinksInPath],
                  @"wrong Metal device image");
            id<MTLCommandQueue> q = [device newCommandQueue];
            check(q != nil, @"no command queue");
            stage(@"queue");
            if ([work isEqual:@"system"]) systemLibrary(q);
            else if ([work isEqual:@"mps-blur"]) mpsBlur(q);
            else if ([work isEqual:@"mps-matrix"]) mpsMatrix(q);
            else render(work, q);
            stage(@"verify");
        } @catch (NSException *exception) {
            report[@"error"] = exception.reason ?: exception.name;
            stage(@"error");
        }
        diagnostics();
        emit(report);
        return report[@"error"] ? 1 : 0;
    }
}
