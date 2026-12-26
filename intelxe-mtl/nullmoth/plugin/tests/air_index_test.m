// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#define NVMTL_RELEASE 1
#import <NVMTLDevice.m>
#include <assert.h>
#include <mach-o/dyld.h>

static unsigned mapped_llvm(void) {
    unsigned n = 0;
    for (uint32_t i = 0; i < _dyld_image_count(); i++) {
        const char *path = _dyld_get_image_name(i);
        if (path && strstr(path, "/libLLVM.dylib")) n++;
    }
    return n;
}

// This is the driver's actual embedded Metal library. No installed translator,
// SDK compiler, disk cache, seed pack or hardware device is required.
static void check_index(void) {
    unsigned before = mapped_llvm();
    NSData *data = [NSData dataWithBytes:nvconv_metallib length:nvconv_metallib_len];
    NSMutableArray *records = [NSMutableArray new];
    NSDictionary *stages = nil, *airs = nil;
    NVMTLLibrary *lib = [NVMTLLibrary new];
    lib->_fns = nvmtl_index_metallib_uncached(data, &stages, &airs, records);
    lib->_raw = data; lib->_stages = stages; lib->_airs = airs;
    lib->_externs = nvmtl_externs_of_airs(airs);
    NSSet *names = [NSSet setWithArray:@[@"nvconv3_b", @"nvconv3_s", @"nvconv4_b", @"nvconv4_s",
                                         @"nvconv5_b", @"nvconv5_s", @"nvconv_cmp"]];
    assert([[NSSet setWithArray:lib.functionNames] isEqual:names]);
    assert(![lib newFunctionWithName:@"missing"] && records.count == 7 && !lib->_externs.count);
    unsigned graphs = 0;
    for (NSString *name in names) {
        NVMTLFunction *fn = (id)[lib newFunctionWithName:name];
        assert(fn && [fn.name isEqual:name] && fn.functionType == MTLFunctionTypeKernel);
        assert(fn->_nativeBitcode && !fn->_air && !fn->_spirv && !fn->_nativeResolved);
        assert([stages[name] isEqual:@"kernel"]);
        BOOL fromMeta = NO;
        NSString *text = nvmtl_argument_air_ex(fn, &fromMeta);
        assert(fromMeta && text && nvmtl_seed_metadata_closed(text) && !fn->_air);
        assert(![text containsString:@"define "] && [nvmtl_air_names(fn)[@"args"] count] > 0);
        graphs++;
        // No fragment may enter the real AIR cache, even after a reflection read.
        fn->_air = @"full module";
        assert([nvmtl_argument_air_ex(fn, &fromMeta) isEqual:@"full module"] && !fromMeta);
    }
    uint64_t hits, fallback, texts, isolated;
    nvmtl_native_bc_counts(&hits, &fallback, &texts, &isolated);
    assert(hits == 7 && !fallback && !texts && !isolated && !atomic_load(&gLazyForced));
    assert(mapped_llvm() == before);
    printf("air_index_test: %u real entry graphs, no LLVM or IR decode\n", graphs);
}

static void check_mixed_slots(void) {
    // Slot zero was shadowed. The two surviving modules resolve each other's
    // references, including a definition that is not an entry point.
    NSDictionary *slots = @{@"a":@1, @"b":@2, @"b_alias":@2};
    NSString *ll = @"define void @callee() { ret void }\ndeclare void @helper()\ndeclare void @external()\n";
    NSArray *symbols = @[@[@[@"lost"], @[@"external"]], @[@[@"callee"], @[@"helper"]], ll];
    assert([nvmtl_bc_externs(slots, symbols) isEqual:@[@"external"]]);
    NSData *data = [NSData data];
    NVMTLLazyAirs *airs = [[NVMTLLazyAirs alloc] initWithSlots:slots blobs:@[data, data, data] decoded:@{@2:ll}];
    assert([airs nativeBlobForKey:@"a"] && ![airs nativeBlobForKey:@"b"] && ![airs nativeBlobForKey:@"unknown"]);
    assert([airs[@"b"] isEqual:ll] && [airs[@"b_alias"] isEqual:ll]);
    NSArray *names = nil; NSString *stage = nil;
    assert(!nvmtl_bc_index_blob(data, NO, &names, &stage) && !names && !stage);
}

static void check_imageblock_classification(void) {
    // The imageblock kind moves when the argument is guarded by a function constant.
    nvbc_entry entry = {"kernel", "kernel", 0, 0};
    uint32_t edges[] = {0, 0, 2, 3, 0, 4, 0, 5, 6};
    nvbc_md nodes[] = {
        {.kind = NVBC_NODE, .refs = {0, 3}}, {.kind = NVBC_NODE, .refs = {3, 1}},
        {.kind = NVBC_NODE, .refs = {4, 5}},
        {.kind = NVBC_STRING, .string = {(const uint8_t *)"air.function_constant", 21}},
        {.kind = NVBC_STRING, .string = {(const uint8_t *)"air.imageblock", 14}},
        {.kind = NVBC_STRING, .string = {(const uint8_t *)"explicit", 8}},
    };
    nvmtl_air_bc m = {.entries = &entry, .entry_count = 1, .nodes = nodes, .edges = edges,
                      .node_count = 6, .edge_count = 9};
    assert(nvmtl_bc_explicit_imageblock(&m));
    nodes[5].string.data = (const uint8_t *)"implicit";
    assert(!nvmtl_bc_explicit_imageblock(&m));
}

static void check_visible_constants(void) {
    // A Core Image stitching input has a slot and native classification but
    // no ordinary SPIR-V entry. A name lookup must not disassemble it.
    unsigned before = mapped_llvm();
    unsigned long forced = atomic_load(&gLazyForced), failed = atomic_load(&gLazyFail);
    NSData *blob = [NSMutableData dataWithLength:32];
    objc_setAssociatedObject(blob, &gBCModeKey, @(NVBC_DEFER), OBJC_ASSOCIATION_RETAIN);
    NVMTLLibrary *lib = [NVMTLLibrary new];
    lib->_stages = @{@"builder":@"visible"};
    lib->_fns = @{};
    lib->_airs = [[NVMTLLazyAirs alloc] initWithSlots:@{@"builder":@0} blobs:@[blob] decoded:nil];
    MTLFunctionConstantValues *cv = [MTLFunctionConstantValues new];
    NSError *error = nil;
    NVMTLFunction *fn = (id)[lib newFunctionWithName:@"builder" constantValues:cv error:&error];
    assert(fn && !error && fn.functionType == MTLFunctionTypeVisible && fn->_fcv == cv);
    assert(fn->_nativeBitcode == blob && !fn->_air && !fn->_spirv);
    assert(![lib newFunctionWithName:@"absent" constantValues:cv error:&error] && error.code == 1);
    assert(mapped_llvm() == before && atomic_load(&gLazyForced) == forced && atomic_load(&gLazyFail) == failed);
}

static void check_ci_roots(void) {
    nvbc_entry entries[] = {{"visible", "ci", 0, 0}, {"visible", "ci", 1, 1}};
    nvbc_function functions[] = {
        {.name = {(const uint8_t *)"blur", 4}}, {.name = {(const uint8_t *)"shadow", 6}}
    };
    nvbc_value values[] = {{.kind = NVBC_FUNCTION}, {.kind = NVBC_FUNCTION, .index = 1}};
    uint32_t edges[] = {3, 5, 6, 4, 5, 6};
    nvbc_md nodes[] = {
        {.kind = NVBC_NODE, .refs = {0, 3}}, {.kind = NVBC_NODE, .refs = {3, 3}},
        {.kind = NVBC_VALUE, .value = 0}, {.kind = NVBC_VALUE, .value = 1},
        {.kind = NVBC_NODE}, {.kind = NVBC_NODE}
    };
    nvmtl_air_bc m = {.entries = entries, .entry_count = 2, .functions = functions, .function_count = 2,
                      .nodes = nodes, .node_count = 6, .edges = edges, .edge_count = 6, .values = values};
    NSString *text = nvmtl_bc_argument_graph(&m, @"shadow", @"visible");
    assert([text hasPrefix:@"!air.ci = !{!1}"] && [text containsString:@"ptr @shadow, "]);
    assert(![text containsString:@"@blur"] && nvmtl_seed_metadata_closed(text));
    assert(!nvmtl_bc_argument_graph(&m, @"absent", @"visible"));
    entries[1].metadata = "intersection";
    assert(!nvmtl_bc_argument_graph(&m, @"shadow", @"visible"));
    entries[1] = entries[0];
    assert(!nvmtl_bc_argument_graph(&m, @"blur", @"visible"));
}

static void check_resolution(void) {
    NVMTLLibrary *lib = [NVMTLLibrary new];
    NSData *blob = [@"bytes" dataUsingEncoding:NSUTF8StringEncoding];
    lib->_stages = @{@"k":@"kernel"};
    lib->_fns = @{@"k":blob};
    lib->_airs = @{@"k":@"@air.dyld_lib_table = external global i32\n"};
    NVMTLFunction *fn = [NVMTLFunction new];
    fn->_fname = @"k"; fn->_stage = @"kernel"; fn->_lib = lib; fn->_nativeBitcode = blob;
    fn->_specName = @"specialized";
    dispatch_apply(16, dispatch_get_global_queue(QOS_CLASS_DEFAULT, 0), ^(size_t i) {
        (void)i;
        assert(nvmtl_resolve_function(fn, NULL));
    });
    assert(fn->_needsLink && fn->_nativeResolved && !fn->_spirv && [fn.name isEqual:@"specialized"]);
    assert([nvmtl_fn_air(fn) isEqual:lib->_airs[@"k"]]);
}

int main(void) {
    @autoreleasepool {
        setenv("NVMTL_NO_SEED_CACHE", "1", 1);
        setenv("NVMTL_NO_NATIVE_BC", "0", 1);
        check_index();
        check_mixed_slots();
        check_visible_constants();
        check_ci_roots();
        check_imageblock_classification();
        check_resolution();
    }
    return 0;
}
