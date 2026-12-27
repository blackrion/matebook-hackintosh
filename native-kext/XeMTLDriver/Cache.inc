// SPDX-License-Identifier: MIT
#include "compiler/isa_cache.h"
#include "intel/dev/intel_device_info.h"
#include <sys/stat.h>

static NSString *directory;
static nm_isa_cache *computeCache;
static NSCache *pipelines;
static void initCache(void) {
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        pipelines = [NSCache new];
        pipelines.countLimit = 16;
        NSString *dir = NSProcessInfo.processInfo.environment[@"XE_ISA_CACHE_DIR"];
        if (!dir.length) dir = [NSTemporaryDirectory() stringByAppendingPathComponent:@"XeMTL-7D55-v2"];
        mkdir(dir.fileSystemRepresentation, 0700);
        // nm_isa_get keys on AIR and workgroup size, not forced SIMD width.
        NSString *simd = NSProcessInfo.processInfo.environment[@"INTEL_SIMD_DEBUG"];
        if ([simd isEqual:@"cs16"] || [simd isEqual:@"cs32"]) {
            dir = [dir stringByAppendingPathComponent:simd];
            mkdir(dir.fileSystemRepresentation, 0700);
        }
        computeCache = nm_isa_open(dir.fileSystemRepresentation);
        if (computeCache) directory = dir;
    });
}

// Linked stages cannot use nm_isa_get (compute-only). Serialize just the
// scalar inputs of render_batch.h. Never persist Mesa pointers or padding.
#define FIELDS(X) X(vs.base.dispatch_mode) X(sampled) X(vs.base.base.program_size) X(fs.base.program_size) \
 X(vs.uses_instanceid) X(vs.uses_vertexid) X(vs.base.urb_read_length) X(vs.base.base.dispatch_grf_start_reg) \
 X(vs.base.base.total_scratch) X(fs.base.total_scratch) X(fs.dispatch_16) X(fs.prog_offset_16) \
 X(fs.num_varying_inputs) X(fs.flat_inputs) X(fs.barycentric_interp_modes) X(fs.uses_vmask) \
 X(fs.dispatch_grf_start_reg_16) X(fs.uses_src_depth) X(fs.uses_src_w) \
 X(fs.uses_depth_w_coefficients) X(fs.uses_kill) X(urb.deref_block_size) \
 X(multisample) X(dual_texture) X(vs_threads) X(ps_threads) X(push_kb)
typedef struct {
    uint32_t fields[32], size[4], start[4], entries[4];
    uint8_t key[32];
} RenderHeader;

static NSData *renderRecord(NSData *key, const nm_render_program *p) {
    if (p->vs.base.base.program_size > 4096 || p->fs.base.program_size > 64912) return nil;
    RenderHeader h = {0};
    unsigned j = 0;
#define STORE(f) h.fields[j++] = p->f;
    FIELDS(STORE)
#undef STORE
    for (unsigned i=0; i<4; i++) {
        h.size[i]=p->urb.size[i]; h.start[i]=p->urb.start[i]; h.entries[i]=p->urb.entries[i];
    }
    memcpy(h.key,key.bytes,32);
    NSMutableData *record = [NSMutableData dataWithBytes:&h length:sizeof(h)];
    [record appendBytes:p->vs_code length:p->vs.base.base.program_size];
    [record appendBytes:p->fs_code length:p->fs.base.program_size];
    [record appendData:digest(record)];
    return record;
}

static void persist(NSString *path, NSData *key, const nm_render_program *p) {
    if (!path) return;
    NSData *record=renderRecord(key,p);
    if ([record writeToFile:path atomically:YES]) chmod(path.fileSystemRepresentation,0600);
}

static BOOL restore(NSData *record, NSData *key, nm_render_program *out, struct intel_device_info *dev,
                    NSData *__strong *storage) {
    RenderHeader h;
    if (record.length < sizeof(h)+32) return NO;
    memcpy(&h,record.bytes,sizeof(h));
    NSUInteger n = record.length-32;
    const uint8_t *bytes = record.bytes;
    if (memcmp(h.key,key.bytes,32) ||
        memcmp(digest([record subdataWithRange:NSMakeRange(0,n)]).bytes,bytes+n,32)) return NO;
    nm_render_program p = {0};
    unsigned j = 0;
#define LOAD(f) p.f = h.fields[j++];
    FIELDS(LOAD)
#undef LOAD
    unsigned v=p.vs.base.base.program_size, f=p.fs.base.program_size;
    if (!v || !f || v>4096 || f>64912 || v%4 || f%4 || sizeof(h)+v+f!=n ||
        !intel_get_device_info_for_build(0x7d55,dev)) return NO;
    dev->mem_alignment=4096;
    p.dev=dev;
    for (unsigned i=0; i<4; i++) {
        p.urb.size[i]=h.size[i]; p.urb.start[i]=h.start[i]; p.urb.entries[i]=h.entries[i];
    }
    *storage=record;
    p.vs_code=(const unsigned *)(bytes+sizeof(h));
    p.fs_code=p.vs_code+v/4;
    *out=p;
    return YES;
}
#undef FIELDS

static NSData *readRecord(NSString *path) {
    struct stat st;
    if (!path || lstat(path.fileSystemRepresentation,&st) || !S_ISREG(st.st_mode) ||
        st.st_uid != geteuid() || (st.st_mode & 0077) || st.st_size > (off_t)sizeof(RenderHeader)+4096+64912+32) return nil;
    return [NSData dataWithContentsOfFile:path];
}
