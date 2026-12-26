// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Manual differential test. Build like packed_fc_test.m with -O2, put the
// executable beside air-runtime, and pass .metallib paths as arguments.
// Set CHECK_ARGUMENTS=1 to compare reflection and indirect buffer fields too.
#define NVMTL_RELEASE 1
#import <NVMTLDevice.m>
#include "nvmtl_air_bitcode.h"

static NSString *symbol(nvbc_string s) {
    return [[NSString alloc] initWithBytes:s.data length:s.len encoding:NSUTF8StringEncoding];
}

static uint64_t now_ns(void) { return clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW); }

static struct {
    unsigned blobs, hits, fallback, errors, entries, visible, externs, no_entry;
    unsigned graphs, graphFallback, buffers;
    uint64_t native, legacy;
} totals;

static BOOL check_arguments(NSString *meta, NSString *ll, NSString *name) {
    NVMTLFunction *a = [NVMTLFunction new], *b = [NVMTLFunction new];
    a->_fname = b->_fname = name;
    a->_air = meta; b->_air = ll;
    if (![nvmtl_air_names(a) isEqual:nvmtl_air_names(b)]) return NO;
    if (![ll containsString:@"!\"air.indirect_buffer\""]) return YES;
    NSMutableIndexSet *indices = [NSMutableIndexSet new];
    for (NSString *line in [ll componentsSeparatedByString:@"\n"]) {
        if (![line containsString:@"!\"air.indirect_buffer\""]) continue;
        NSInteger ix = nvmtl_air_i32_after(line, @"air.location_index");
        if (ix >= 0) [indices addIndex:(NSUInteger)ix];
    }
    for (NSUInteger i = indices.firstIndex; i != NSNotFound; i = [indices indexGreaterThanIndex:i]) {
        NSUInteger s1, a1, s2, a2;
        NSArray *x = nvmtl_air_argbuf_layout(a, i, &s1, &a1);
        NSArray *y = nvmtl_air_argbuf_layout(b, i, &s2, &a2);
        if (s1 != s2 || a1 != a2 || ![x isEqual:y]) return NO;
        if (y.count || s2) totals.buffers++;
    }
    return YES;
}

static void check_blob(NSData *air, BOOL dynamic, const char *path, NSUInteger offset) {
    totals.blobs++;
    uint64_t start = now_ns();
    nvmtl_air_bc m;
    BOOL ok = nvmtl_air_bc_read(air.bytes, air.length, &m) == NVMTL_AIR_BC_OK;
    NSMutableArray *names = [NSMutableArray new];
    NSMutableSet *decl = [NSMutableSet new], *defs = [NSMutableSet new];
    NSString *stage = nil;
    if (ok) {
        for (unsigned j = 0; j < m.entry_count; j++) {
            nvbc_entry e = m.entries[j];
            [names addObject:symbol(m.functions[e.function].name)];
            stage = @(e.stage);
        }
        for (unsigned j = 0; j < m.function_count; j++) {
            nvbc_function f = m.functions[j];
            if (f.intrinsic) continue;
            NSString *s = symbol(f.name);
            [(f.declaration ? decl : defs) addObject:s];
            if (dynamic && !m.entry_count && f.exported) { [names addObject:s]; stage = @"visible"; }
        }
        [decl minusSet:defs];
    }
    totals.native += now_ns() - start;
    BOOL check = getenv("CHECK_ARGUMENTS") && m.entry_count == 1 && ![stage isEqual:@"visible"];
    NSString *meta = check ? nvmtl_bc_argument_graph(&m, names.firstObject, stage) : nil;
    start = now_ns();
    nvmtl_air_bc_dispose(&m);
    totals.native += now_ns() - start;

    start = now_ns();
    NSString *ll = nvmtl_air_in_memory(air), *entry = nil, *expectedStage = nil;
    NSArray *expected = nil;
    if (ll && nvmtl_entry_of(ll, &entry, &expectedStage)) expected = @[entry];
    else if (ll) {
        expected = nvmtl_visible_of(ll);
        if (!expected.count && dynamic) expected = nvmtl_exported_defs(ll);
        if (expected.count) expectedStage = @"visible";
    }
    NSSet *ext = ll ? [NSSet setWithArray:nvmtl_externs_uncached(@{@"blob":ll})] : nil;
    totals.legacy += now_ns() - start;
    if (!ok) {
        if (++totals.fallback <= 10) fprintf(stderr, "fallback %s +%lu\n", path, (unsigned long)offset);
        return;
    }
    totals.hits++;
    totals.entries += names.count;
    totals.externs += decl.count;
    if ([stage isEqual:@"visible"]) totals.visible += names.count;
    if (!names.count) totals.no_entry++;
    if (check && !meta) totals.graphFallback++;
    if (meta) {
        totals.graphs++;
        if (!check_arguments(meta, ll, names.firstObject) && ++totals.errors <= 12)
            fprintf(stderr, "argument mismatch %s +%lu %s\n", path, (unsigned long)offset, [names.firstObject UTF8String]);
    }
    if (!ll || ![expected isEqual:names] || (stage != expectedStage && ![stage isEqual:expectedStage]) ||
        ![decl isEqual:ext]) {
        if (++totals.errors <= 12)
            fprintf(stderr, "mismatch %s +%lu native=%s/%lu/%s ll=%s/%lu/%s externs=%lu/%lu\n",
                    path, (unsigned long)offset, stage.UTF8String, (unsigned long)names.count,
                    [names.firstObject UTF8String], expectedStage.UTF8String, (unsigned long)expected.count,
                    [expected.firstObject UTF8String], (unsigned long)decl.count, (unsigned long)ext.count);
    }
}

int main(int argc, char **argv) {
    @autoreleasepool {
        if (argc < 2 || !nvmtl_bitcode_reader_ready()) return 2;
        NSMutableSet *seen = [NSMutableSet new];
        for (int i = 1; i < argc; i++) @autoreleasepool {
            NSString *path = [@(argv[i]) stringByResolvingSymlinksInPath];
            if ([seen containsObject:path]) continue;
            [seen addObject:path];
            NSData *file = [NSData dataWithContentsOfFile:path options:NSDataReadingMappedIfSafe error:nil];
            if (!file) return 2;
            const uint8_t *p = file.bytes;
            BOOL dynamic = file.length > 10 && !memcmp(p, "MTLB", 4) && p[10] == 2;
            unsigned before = totals.blobs, fallbacks = totals.fallback, errors = totals.errors;
            for (NSUInteger j = 0; j + 20 <= file.length; j++) {
                if (nvbc_u32(p+j) != 0x0b17c0de) continue;
                uint32_t off = nvbc_u32(p+j+8), len = nvbc_u32(p+j+12);
                if (off < 20 || len < 4 || (uint64_t)off + len > file.length - j ||
                    nvbc_u32(p+j+off) != 0xdec04342) continue;
                @autoreleasepool {
                    check_blob([file subdataWithRange:NSMakeRange(j, (NSUInteger)off + len)], dynamic, argv[i], j);
                }
                j += (NSUInteger)off + len - 1;
            }
            printf("blobs=%u fallback=%u errors=%u %s\n", totals.blobs-before,
                   totals.fallback-fallbacks, totals.errors-errors, argv[i]);
            fflush(stdout);
        }
        if (getenv("CHECK_ARGUMENTS"))
            printf("argument_graphs=%u full_ir_required=%u indirect_buffers=%u\n", totals.graphs, totals.graphFallback, totals.buffers);
        printf("archives=%lu blobs=%u hits=%u fallback=%u mismatch=%u entries=%u visible=%u "
               "externs=%u no_entry=%u native_ms=%.3f legacy_ms=%.3f speedup=%.1fx\n",
               (unsigned long)seen.count, totals.blobs, totals.hits, totals.fallback, totals.errors,
               totals.entries, totals.visible, totals.externs, totals.no_entry, totals.native / 1e6,
               totals.legacy / 1e6, (double)totals.legacy / (totals.native ?: 1));
        return totals.errors || !totals.hits;
    }
}
