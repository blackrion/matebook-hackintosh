// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// clang -O2 -fobjc-arc -framework Foundation -framework Metal air_cold_probe.m -o <out>/air_cold_probe
// Run via hacktion run --plugin <bundle> -- <out>/air_cold_probe [--lookup] <metallibs...>
// Use fresh processes with NVMTL_PROCESS_ENV=1 NVMTL_NO_SEED_CACHE=1 NVMTL_IDXCACHE_OFF=1
// NVMTL_AIRCACHE='' NVMTL_BG_XLATE=0 NVMTL_NO_NATIVE_BC=0 (then 1).
// --pipeline <name> builds one compute pipeline after measuring metadata on one archive.
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <CommonCrypto/CommonDigest.h>
#import <mach-o/dyld.h>
#import <objc/runtime.h>
#include <dlfcn.h>
#include <time.h>

@protocol AirProbeExterns
- (NSArray<NSString *> *)externFunctionNames;
@end
typedef void (*bc_counts_fn)(uint64_t *, uint64_t *, uint64_t *, uint64_t *);

static BOOL llvm_mapped(void) {
    for (uint32_t i = 0; i < _dyld_image_count(); i++) {
        const char *image = _dyld_get_image_name(i);
        if (image && strstr(image, "/libLLVM.dylib")) return YES;
    }
    return NO;
}

static NSString *digest(NSArray *rows) {
    NSData *d = [NSJSONSerialization dataWithJSONObject:rows options:0 error:NULL];
    if (!d || d.length > UINT32_MAX) return nil;
    uint8_t bytes[CC_SHA256_DIGEST_LENGTH];
    CC_SHA256(d.bytes, (CC_LONG)d.length, bytes);
    NSMutableString *s = [NSMutableString new];
    for (unsigned i = 0; i < sizeof bytes; i++) [s appendFormat:@"%02x", bytes[i]];
    return s;
}

static uint64_t now_ns(void) { return clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW); }

int main(int argc, char **argv) {
    @autoreleasepool {
        int first = 1;
        BOOL lookup = argc > 1 && !strcmp(argv[1], "--lookup");
        NSString *pipeline = nil;
        if (lookup) first++;
        else if (argc == 4 && !strcmp(argv[1], "--pipeline")) { pipeline = @(argv[2]); first = 3; }
        if (first >= argc || !getenv("NVMTL_BUNDLE")) return 2;
        id<MTLDevice> device = MTLCreateSystemDefaultDevice();
        const char *image = device ? class_getImageName(object_getClass(device)) : NULL;
        NSString *expected = [@(getenv("NVMTL_BUNDLE")) stringByAppendingPathComponent:@"Contents/MacOS/NVMTLDriver"];
        if (!image || ![[@(image) stringByResolvingSymlinksInPath] isEqual:expected.stringByResolvingSymlinksInPath]) {
            fprintf(stderr, "wrong device image: %s\n", image ?: "(none)");
            return 3;
        }
        void *handle = dlopen(image, RTLD_LAZY | RTLD_NOLOAD);
        bc_counts_fn counts = handle ? dlsym(handle, "nvmtl_native_bc_counts") : NULL;
        if (!counts) return 4;
        BOOL before = llvm_mapped();
        NSMutableArray *results = [NSMutableArray new];
        uint64_t totalIndex = 0, totalLookup = 0;
        for (int i = first; i < argc; i++) @autoreleasepool {
            NSString *path = @(argv[i]);
            NSError *error = nil;
            NSData *file = [NSData dataWithContentsOfFile:path options:NSDataReadingMappedIfSafe error:&error];
            if (!file) { fprintf(stderr, "%s\n", error.description.UTF8String); return 5; }
            dispatch_data_t data = dispatch_data_create(file.bytes, file.length, NULL, DISPATCH_DATA_DESTRUCTOR_DEFAULT);
            uint64_t t = now_ns();
            id<MTLLibrary> lib = [device newLibraryWithData:data error:&error];
            if (!lib) { fprintf(stderr, "load %s: %s\n", argv[i], error.description.UTF8String); return 6; }
            NSArray *names = lib.functionNames;
            NSArray *ext = [(id<AirProbeExterns>)lib externFunctionNames];
            uint64_t indexNS = now_ns() - t;
            totalIndex += indexNS;
            BOOL indexLLVM = llvm_mapped();
            names = [names sortedArrayUsingSelector:@selector(compare:)];
            ext = [ext sortedArrayUsingSelector:@selector(compare:)];
            NSMutableArray *functions = [NSMutableArray new], *missing = [NSMutableArray new];
            t = now_ns();
            if (lookup) for (NSString *name in names) @autoreleasepool {
                id<MTLFunction> fn = [lib newFunctionWithName:name];
                if (!fn) [missing addObject:name];
                [functions addObject:@[name, fn.name ?: [NSNull null], @(fn.functionType)]];
            }
            uint64_t lookupNS = lookup ? now_ns() - t : 0;
            totalLookup += lookupNS;
            NSString *hash = digest(@[names, ext ?: @[], functions]);
            if (!hash) return 7;
            [results addObject:@{@"path":path, @"names":@(names.count), @"externs":@(ext.count),
                @"lookup_count":@(functions.count), @"nil_lookups":missing, @"metadata_sha256":hash,
                @"index_ms":@(indexNS / 1e6), @"lookup_ms":@(lookupNS / 1e6),
                @"llvm_after_index":@(indexLLVM), @"llvm_after_lookup":@(llvm_mapped())}];
            if (pipeline) {
                id<MTLFunction> fn = [lib newFunctionWithName:pipeline];
                BOOL afterLookup = llvm_mapped();
                id<MTLComputePipelineState> ps = fn ? [device newComputePipelineStateWithFunction:fn error:&error] : nil;
                if (!ps) { fprintf(stderr, "pipeline: %s\n", error.description.UTF8String ?: "no function"); return 8; }
                [results addObject:@{@"pipeline":pipeline, @"execution_width":@(ps.threadExecutionWidth),
                                     @"llvm_after_lookup":@(afterLookup), @"llvm_after_pipeline":@(llvm_mapped())}];
            }
        }
        uint64_t hits, fallback, text, isolated;
        counts(&hits, &fallback, &text, &isolated);
        NSDictionary *report = @{@"image":@(image), @"device":device.name, @"llvm_before":@(before),
            @"libLLVM_mapped":@(llvm_mapped()), @"native_hits":@(hits), @"fallbacks":@(fallback),
            @"air_text_requests":@(text), @"isolated_decodes":@(isolated), @"index_ms":@(totalIndex / 1e6),
            @"lookup_ms":@(totalLookup / 1e6), @"archives":results};
        NSData *json = [NSJSONSerialization dataWithJSONObject:report options:NSJSONWritingSortedKeys error:NULL];
        if (!json || fwrite(json.bytes, 1, json.length, stdout) != json.length) return 9;
        puts("");
    }
    return 0;
}
