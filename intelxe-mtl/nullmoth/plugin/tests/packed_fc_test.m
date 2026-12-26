// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#define NVMTL_RELEASE 1
#import <NVMTLDevice.m>
#include <assert.h>

static NVMTLFunction *entry(NSString *stage) {
    NVMTLFunction *f = [NVMTLFunction new];
    f->_fname = @"example";
    f->_stage = stage;
    f->_hasAirBitcodeSha256 = f->_hasSpvpackMeta = YES;
    f->_airBitcodeSha256[0] = 1;
    f->_spvpackReflJson = [@"{\"base\":1}" dataUsingEncoding:NSUTF8StringEncoding];
    return f;
}

static void check_argument_metadata(void) {
    NVMTLLibrary *lib = [NVMTLLibrary new];
    lib->_airs = @{@"example":@"original AIR for linking"};
    NSString *text = @"!air.kernel = !{!1}\n!1 = !{ptr @example, !2, !3}\n!2 = !{}\n!3 = !{!4}\n"
                     @"!4 = !{i32 0, !\"air.buffer\", !\"air.location_index\", i32 0, !\"air.arg_name\", !\"info\"}\n";
    objc_setAssociatedObject(lib->_airs, &gPackArgKey, @{@"example":text}, OBJC_ASSOCIATION_RETAIN);
    NVMTLFunction *f = entry(@"kernel");
    f->_lib = lib;
    assert([nvmtl_air_names(f)[@"args"][@"buffer:0"] isEqual:@"info"] && !f->_air);
    assert([nvmtl_fn_air(f) isEqual:@"original AIR for linking"]);
    NVMTLFunction *stale = entry(@"kernel");
    stale->_lib = lib;
    NSString *broken = [text stringByReplacingOccurrencesOfString:@"!3 = !{!4}" withString:@"!3 = !{!9}"];
    objc_setAssociatedObject(lib->_airs, &gPackArgKey, @{@"example":broken}, OBJC_ASSOCIATION_RETAIN);
    assert([nvmtl_argument_air(stale) isEqual:@"original AIR for linking"]);
    NVMTLFunction *wrongStage = entry(@"fragment");
    wrongStage->_lib = lib;
    objc_setAssociatedObject(lib->_airs, &gPackArgKey, @{@"example":text}, OBJC_ASSOCIATION_RETAIN);
    assert([nvmtl_argument_air(wrongStage) isEqual:@"original AIR for linking"]);
}

static void check_variant(void) {
    unsigned char digest[32], other[32];
    memset(gXlateTag, 'a', 71);
    memcpy(gXlateTag, "sha256-", 7);
    gXlateTag[71] = 0;
    NVMTLFunction *f = entry(@"vertex");
    NSDictionary *values = @{@"3":@[@1], @"0":@[@0]};
    NSString *key = nvmtl_pack_fc_key(f, values, digest);
    assert(key && [key isEqual:nvmtl_pack_fc_key(f, (@{@"0":@[@0], @"3":@[@1]}), other)]);
    assert(![key isEqual:nvmtl_pack_fc_key(f, (@{@"0":@[@1], @"3":@[@1]}), other)]);
    assert(![key isEqual:nvmtl_pack_fc_key(entry(@"kernel"), values, other)]);
    assert(!nvmtl_pack_fc_key(nil, values, other));
    NVMTLFunction *cold = entry(@"vertex");
    cold->_air = @"example input";
    cold->_fc = values;
    NSString *module = nvmtl_spvcache_name_digest(other, @"fc1");
    NSString *refl = nvmtl_reflection_key(cold, cold->_air, cold->_stage);
    assert(nvmtl_pack_fc_name(module, @"fc1") && !nvmtl_pack_fc_name(module, @"refl1"));
    assert(!nvmtl_pack_fc_name([@"../" stringByAppendingString:module], @"fc1"));
    assert(!nvmtl_pack_fc_name([module stringByAppendingString:@".refused"], @"fc1"));
    assert(!nvmtl_pack_fc_hit(f, key, NULL, NULL, NULL, 0));
    nvmtl_pack_fc_record(cold, key, module, digest);
    const uint32_t words[] = {0x07230203, 0x10000, 0, 2, 0};
    NSData *code = [NSData dataWithBytes:words length:sizeof words];
    [nvmtl_memo() setObject:code forKey:module];
    assert(!nvmtl_pack_fc_hit(f, key, NULL, NULL, NULL, 0));
    [nvmtl_memo() setObject:[@"[]" dataUsingEncoding:NSUTF8StringEncoding] forKey:refl];
    assert(!nvmtl_pack_fc_hit(f, key, NULL, NULL, NULL, 0));
    assert(!f->_spirv && !f->_refl);
    [nvmtl_memo() setObject:[@"{\"binding\":42}" dataUsingEncoding:NSUTF8StringEncoding] forKey:refl];
    assert(nvmtl_pack_fc_hit(f, key, NULL, NULL, NULL, 0));
    assert([f->_spirv isEqual:code] && !f->_air && !f->_fcSpec);
    assert([nvmtl_function_reflection(f)[@"binding"] intValue] == 42);
    assert(!nvmtl_function_reflection(f)[@"base"]);
    [nvmtl_memo() setObject:[@"null" dataUsingEncoding:NSUTF8StringEncoding] forKey:key];
    assert(!nvmtl_pack_fc_hit(entry(@"vertex"), key, NULL, NULL, NULL, 0));
}

// A replayed MPS specialization has the same bitcode identity as its
// producer, but no materialized AIR. The first hit migrates a text-keyed
// variant. The second must work without decoding or even retaining text.
static int unexpected_translation(const char *ll, const char *stage, uint8_t **out, size_t *length,
                                  char *error, size_t capacity) {
    (void)ll; (void)stage; (void)out; (void)length; (void)error; (void)capacity;
    assert(0 && "unexpected translation");
    return -1;
}

static void check_sampler_replay(void) {
    (void)nvmtl_xlate_ready();
    xlate = unexpected_translation;
    memset(gXlateTag, 'a', 71);
    memcpy(gXlateTag, "sha256-", 7);
    gXlateTag[71] = 0;
    NVMTLFunction *cold = entry(@"kernel"), *replay = entry(@"kernel");
    cold->_air = @"sampler variant test";
    cold->_fc = replay->_fc = @{@"0": @[@1]};
    NSDictionary *samplers = @{@"0": @{@"normalized": @NO}};
    NSDictionary *config = @{@"stage":cold->_stage, @"entry":cold->_fname, @"constants":cold->_fc,
                             @"samplers":samplers, @"threadgroup":@{}};
    NSData *json = [NSJSONSerialization dataWithJSONObject:config options:NSJSONWritingSortedKeys error:NULL];
    NSString *legacy = nvmtl_spvcache_name_air(nvmtl_air_state(cold->_air), json, @"variant1");
    const uint32_t words[] = {0x07230203, 0x10000, 0, 2, 0};
    NSData *code = [NSData dataWithBytes:words length:sizeof words];
    [nvmtl_memo() setObject:code forKey:legacy];
    assert([nvmtl_translate_variant(cold, samplers, nil, NULL) isEqual:code]);
    [nvmtl_memo() removeAllObjects];
    assert([nvmtl_translate_variant(replay, samplers, nil, NULL) isEqual:code]);
    assert(!replay->_air);
    assert(!nvmtl_translate_variant(replay, @{@"1": @{}}, nil, NULL));
    assert(!nvmtl_translate_variant(replay, samplers, @{@"0": @16}, NULL));
    replay->_fc = @{@"0": @[@2]};
    assert(!nvmtl_translate_variant(replay, samplers, nil, NULL));
    replay->_fc = cold->_fc;
    replay->_airBitcodeSha256[31] = 2;
    assert(!nvmtl_translate_variant(replay, samplers, nil, NULL));
    replay->_airBitcodeSha256[31] = 0;
    gXlateTag[7] = 'b';
    assert(!nvmtl_translate_variant(replay, samplers, nil, NULL));
}

static unsigned imported, attached;
static VkResult fake_import(VkDevice d, VkSemaphore sem, uint32_t sid, uint32_t flags, uint64_t *point, uint32_t *n) {
    (void)d; (void)sem;
    assert(++imported == sid && flags == (sid == 2 ? 2u : 1u));
    *point = sid; *n = sid + 1;
    return VK_SUCCESS;
}
static VkResult fake_attach(VkDevice d, VkFence f, VkSemaphore sem, uint64_t p, uint32_t sid, uint32_t flags) {
    (void)d; (void)f; (void)sem; (void)p;
    assert(++attached == sid && flags == (sid == 2 ? 1u : 2u));
    return VK_SUCCESS;
}
static void check_sync(void) {
    panv_surf_import = fake_import; panv_surf_attach = fake_attach;
    nvk_cmdbuf c = {0};
    for (unsigned sid = 1; sid <= 28; ++sid) assert(!nvmtl_isync_add(&c.isync, sid, 0));
    assert(!nvmtl_isync_add(&c.isync, 2, 1));
    assert(nvmtl_isync_import(&c) == 28 && imported == 28);
    nvmtl_isync_attach(&c, (VkFence)1);
    assert(attached == 28 && atomic_load(&g_isync_attached) == 28 && atomic_load(&g_isync_waits_added) == 434);
    nvmtl_isync_free(&c.isync);
}
int main(void) {
    @autoreleasepool {
        struct stat st = {.st_mode = S_IFREG | 0600, .st_nlink = 1};
        assert(pt_marker_allowed(&st));
        st.st_uid = 501; assert(!pt_marker_allowed(&st));
        st.st_uid = 0; st.st_nlink = 2; assert(!pt_marker_allowed(&st));
        st.st_nlink = 1; st.st_mode = S_IFLNK | 0600; assert(!pt_marker_allowed(&st));
        st.st_mode = S_IFREG | 0660; assert(!pt_marker_allowed(&st));
        unsetenv("NVMTL_PRODTIME");
        assert(!pt_begin());
        NSString *cache = [NSTemporaryDirectory() stringByAppendingPathComponent:NSUUID.UUID.UUIDString];
        setenv("NVMTL_SPVCACHE", cache.fileSystemRepresentation, 1);
        setenv("NVMTL_AIRCACHE", cache.fileSystemRepresentation, 1);
        setenv("NVMTL_SPVCACHE_KEEP_STALE", "1", 1);
        check_variant();
        check_argument_metadata();
        check_sync();
        check_sampler_replay();
        [[NSFileManager defaultManager] removeItemAtPath:cache error:NULL];
    }
    puts("packed FC, specialized reflection, release timing and 28-SID synchronization passed");
}
