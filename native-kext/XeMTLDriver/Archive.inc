// SPDX-License-Identifier: MIT
// 25G342 / 7D55 only. No process addresses, Mesa objects or struct padding.
@interface XeBinaryArchive : NSObject <MTLBinaryArchive>
@property (copy) NSString *label;
@property (readonly) id<MTLDevice> device;
- (instancetype)initWithDevice:(id<MTLDevice>)device url:(NSURL *)url;
- (NSData *)lookup:(NSData *)key;
@end

static NSData *computeKey(XeMTLFunction *f) {
    if (![f isMemberOfClass:XeMTLFunction.class] || f.functionType!=MTLFunctionTypeKernel ||
        !([f.name isEqual:@"vec_add"] || ([f.name isEqual:@"specialize"] && f->_air.specialization))) return nil;
    NSArray *identity=@[@"compute",@(NM_ISA_ABI),f.name,f->_key,
                        NSProcessInfo.processInfo.environment[@"INTEL_SIMD_DEBUG"] ?: @""];
    return digest([NSPropertyListSerialization dataWithPropertyList:identity
        format:NSPropertyListBinaryFormat_v1_0 options:0 error:NULL]);
}

#define CS_FIELDS(X) X(binary_size) X(prog_offset) X(simd_size) X(local_size[0]) X(local_size[1]) X(local_size[2]) \
    X(push_size) X(curbe_read_length) X(scratch_bytes) X(shared_bytes) X(preferred_slm) X(uses_barrier) \
    X(grf_count) X(threads_per_tg) X(right_mask) X(generate_local_id) X(walk_order) X(max_cs_threads) \
    X(uses_inline_data) X(num_buffers)
typedef struct { uint32_t words[20]; } CSHeader;
static NSData *computeRecord(const nm_intel_cs_binary_t *b) {
    if (!b || !b->validated || b->binary_size>4096) return nil;
    CSHeader h={};
    unsigned i=0;
#define SAVE(f) h.words[i++]=b->f;
    CS_FIELDS(SAVE)
#undef SAVE
    NSMutableData *record=[NSMutableData dataWithBytes:&h length:sizeof(h)];
    [record appendBytes:b->binary length:b->binary_size];
    return record;
}
static id<MTLComputePipelineState> loadCompute(NSData *record, BOOL specialized) {
    CSHeader h;
    if (record.length<=sizeof(h) || record.length>sizeof(h)+4096) return nil;
    memcpy(&h,record.bytes,sizeof(h));
    nm_intel_cs_binary_t b={};
    unsigned i=0;
#define LOAD(f) b.f=h.words[i++];
    CS_FIELDS(LOAD)
#undef LOAD
    if (b.binary_size!=record.length-sizeof(h) || b.prog_offset>=b.binary_size ||
        b.prog_offset%64 || (b.simd_size!=16 && b.simd_size!=32) ||
        b.local_size[0]!=(specialized?32u:64u) || b.local_size[1]!=1 || b.local_size[2]!=1 ||
        b.num_buffers!=(specialized?1u:3u) || b.scratch_bytes || b.shared_bytes ||
        b.uses_barrier || !b.uses_inline_data || b.push_size ||
        b.threads_per_tg*b.simd_size!=b.local_size[0]) return nil;
    XeMTLComputePipelineState *state=[XeMTLComputePipelineState new];
    state->_kernel=calloc(1,sizeof(b));
    if (!state->_kernel || !(b.binary=malloc(b.binary_size))) return nil;
    memcpy(b.binary,(const uint8_t *)record.bytes+sizeof(h),b.binary_size);
    b.validated=true;
    *state->_kernel=b;
    state->_width=b.simd_size;
    state->_code=[NSData dataWithBytes:b.binary length:b.binary_size];
    return state;
}
#undef CS_FIELDS

static NSData *lookupArchive(NSArray *archives, NSData *key, id device) {
    if (key) for (XeBinaryArchive *archive in archives) {
        if (![archive isMemberOfClass:XeBinaryArchive.class] || archive.device!=device) continue;
        NSData *record=[archive lookup:key];
        if (record) return record;
    }
    return nil;
}
static id archiveMiss(NSError **error) {
    return fail(error,MTLBinaryArchiveDomain,MTLBinaryArchiveErrorUnexpectedElement,@"Binary archive miss");
}

@implementation XeBinaryArchive {
    NSMutableDictionary<NSString *,NSData *> *_records;
}
- (instancetype)initWithDevice:(id<MTLDevice>)device url:(NSURL *)url {
    if (!(self=[super init])) return nil;
    _device=device;
    _records=[NSMutableDictionary new];
    if (!url) return self;
    struct stat st;
    if (!url.isFileURL || lstat(url.fileSystemRepresentation,&st) || !S_ISREG(st.st_mode) ||
        st.st_uid!=geteuid() || (st.st_mode&0077) || st.st_size>16*1024*1024) return nil;
    NSData *file=[NSData dataWithContentsOfURL:url];
    if (file.length<=32 || file.length>16*1024*1024) return nil;
    NSData *body=[file subdataWithRange:NSMakeRange(32,file.length-32)];
    if (memcmp(digest(body).bytes,file.bytes,32)) return nil;
    id root=[NSPropertyListSerialization propertyListWithData:body options:0 format:NULL error:NULL];
    if (![root isKindOfClass:NSArray.class] || [root count]!=3 ||
        ![root[0] isEqual:@"XeArchive-7D55-25G342-1"] || ![root[1] isEqual:@(NM_ISA_ABI)] ||
        ![root[2] isKindOfClass:NSDictionary.class] || [root[2] count]>128) return nil;
    for (NSString *key in root[2]) {
        NSData *value=root[2][key];
        if (![key isKindOfClass:NSString.class] || key.length!=44 ||
            ![value isKindOfClass:NSData.class] || !value.length || value.length>70000) return nil;
        _records[key]=value;
    }
    return self;
}
- (NSData *)lookup:(NSData *)key {
    @synchronized(self) { return _records[[key base64EncodedStringWithOptions:0]]; }
}
- (BOOL)store:(NSData *)record key:(NSData *)key error:(NSError **)error {
    @synchronized(self) {
        if (key && record && (_records.count<128 || [self lookup:key])) {
            _records[[key base64EncodedStringWithOptions:0]]=record;
            return YES;
        }
    }
    archiveMiss(error);
    return NO;
}
- (BOOL)addComputePipelineFunctionsWithDescriptor:(MTLComputePipelineDescriptor *)desc error:(NSError **)error {
    NSData *key=computeKey((id)desc.computeFunction);
    XeMTLComputePipelineState *state=key ? (id)[_device newComputePipelineStateWithFunction:desc.computeFunction error:error] : nil;
    return [self store:state ? computeRecord(state->_kernel) : nil key:key error:error];
}
- (BOOL)addRenderPipelineFunctionsWithDescriptor:(MTLRenderPipelineDescriptor *)desc error:(NSError **)error {
    if (desc.rasterSampleCount!=1) { archiveMiss(error); return NO; }
    XeMTLRenderPipelineState *state=(id)[XeMTLDevice xeNewRenderPipelineStateWithDescriptor:desc error:error];
    if (!state || !state->_program) { archiveMiss(error); return NO; }
    return [self store:renderRecord(state->_archiveKey,state->_program) key:state->_archiveKey error:error];
}
- (BOOL)serializeToURL:(NSURL *)url error:(NSError **)error {
    if (!url.isFileURL) { archiveMiss(error); return NO; }
    NSData *body;
    @synchronized(self) {
        body=[NSPropertyListSerialization dataWithPropertyList:@[@"XeArchive-7D55-25G342-1",@(NM_ISA_ABI),_records]
            format:NSPropertyListBinaryFormat_v1_0 options:0 error:error];
    }
    if (!body) return NO;
    NSMutableData *file=[digest(body) mutableCopy];
    [file appendData:body];
    if (![file writeToURL:url options:NSDataWritingAtomic error:error]) return NO;
    if (chmod(url.fileSystemRepresentation,0600)) { archiveMiss(error); return NO; }
    return YES;
}
- (BOOL)addTileRenderPipelineFunctionsWithDescriptor:(MTLTileRenderPipelineDescriptor *)d error:(NSError **)e {
    archiveMiss(e); return NO;
}
- (BOOL)addMeshRenderPipelineFunctionsWithDescriptor:(MTLMeshRenderPipelineDescriptor *)d error:(NSError **)e {
    archiveMiss(e); return NO;
}
- (BOOL)addLibraryWithDescriptor:(MTLStitchedLibraryDescriptor *)d error:(NSError **)e {
    archiveMiss(e); return NO;
}
- (BOOL)addFunctionWithDescriptor:(MTLFunctionDescriptor *)d library:(id<MTLLibrary>)lib error:(NSError **)e {
    archiveMiss(e); return NO;
}
@end
