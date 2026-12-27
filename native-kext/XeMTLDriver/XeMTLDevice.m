// SPDX-License-Identifier: MIT
#import "Offline.h"
#import <IOSurface/IOSurface.h>
#include "XeTransport.h"
#import <CommonCrypto/CommonDigest.h>
#import <IOKit/IOKitLib.h>

// Non-fragile ObjC ABI. No access to private ivars. verify_metal.m checks
// the real superclass chain and method encodings in the running DSC.
@interface _MTLDevice : NSObject
@end
@interface MTLIOAccelDevice : _MTLDevice
- (instancetype)initWithAcceleratorPort:(io_service_t)port;
- (NSString *)name;
- (uint64_t)registryID;
- (id<MTLCommandQueue>)newCommandQueue;
- (id<MTLFence>)newFence;
@end

@interface XeMTLDevice : MTLIOAccelDevice <XeCompiler, XeDeviceFactory>
+ (instancetype)deviceWithAcceleratorPort:(io_service_t)port;
+ (id<MTLRenderPipelineState>)render:(MTLRenderPipelineDescriptor *)desc device:(id)device strict:(BOOL)strict error:(NSError **)error;
@end

// XeABI classes are DSC layout probes only. Their private destructors require
// an initialized system connection and cannot own prototype resources.
// Compile-time method inventories for the inherited private classes.
// Only the Xe classes below publish protocol metadata. The verifier checks
// the actual DSC implementations separately, including missing selectors.
@interface _MTLObjectWithLabel : NSObject @end
@interface _MTLAllocation : _MTLObjectWithLabel @end
@interface _MTLResource : _MTLAllocation @end
@interface MTLIOAccelResource : _MTLResource @end
@interface _MTLCommandQueue : _MTLObjectWithLabel @end
@interface _MTLCommandBuffer : _MTLObjectWithLabel @end

#define XE_METAL_CLASS(base, parent, api, child) \
    @interface base : parent <api> @end \
    @interface child : base <api> @end

XE_METAL_CLASS(MTLIOAccelCommandQueue, _MTLCommandQueue, MTLCommandQueue, XeABIMTLCommandQueue)
XE_METAL_CLASS(MTLIOAccelCommandBuffer, _MTLCommandBuffer, MTLCommandBuffer, XeABIMTLCommandBuffer)
XE_METAL_CLASS(MTLIOAccelBuffer, MTLIOAccelResource, MTLBuffer, XeABIMTLBuffer)
XE_METAL_CLASS(MTLIOAccelTexture, MTLIOAccelResource, MTLTexture, XeABIMTLTexture)
XE_METAL_CLASS(_MTLLibrary, _MTLObjectWithLabel, MTLLibrary, XeMTLLibrary)
XE_METAL_CLASS(_MTLFunction, _MTLObjectWithLabel, MTLFunction, XeMTLFunction)
XE_METAL_CLASS(_MTLComputePipelineState, _MTLAllocation, MTLComputePipelineState, XeMTLComputePipelineState)
XE_METAL_CLASS(_MTLRenderPipelineState, _MTLAllocation, MTLRenderPipelineState, XeMTLRenderPipelineState)
#undef XE_METAL_CLASS

@implementation XeABIMTLCommandQueue
- (id<MTLCommandBuffer>)commandBuffer { return nil; }
- (id<MTLCommandBuffer>)commandBufferWithUnretainedReferences { return nil; }
- (void)addResidencySets:(const id<MTLResidencySet> __unsafe_unretained *)sets count:(NSUInteger)count {}
- (void)removeResidencySets:(const id<MTLResidencySet> __unsafe_unretained *)sets count:(NSUInteger)count {}
@end

@implementation XeABIMTLCommandBuffer
- (id<MTLBlitCommandEncoder>)blitCommandEncoder { return nil; }
- (id<MTLComputeCommandEncoder>)computeCommandEncoder { return nil; }
- (id<MTLParallelRenderCommandEncoder>)parallelRenderCommandEncoderWithDescriptor:(MTLRenderPassDescriptor *)desc {
    return nil;
}
- (id<MTLRenderCommandEncoder>)renderCommandEncoderWithDescriptor:(MTLRenderPassDescriptor *)desc { return nil; }
- (id<MTLResourceStateCommandEncoder>)resourceStateCommandEncoder { return nil; }
@end

@implementation XeABIMTLBuffer
- (id<MTLTexture>)newTextureWithDescriptor:(MTLTextureDescriptor *)desc offset:(NSUInteger)offset
                               bytesPerRow:(NSUInteger)stride { return nil; }
@end

@implementation XeABIMTLTexture
- (void)getBytes:(void *)dst bytesPerRow:(NSUInteger)stride bytesPerImage:(NSUInteger)size
      fromRegion:(MTLRegion)region mipmapLevel:(NSUInteger)level slice:(NSUInteger)slice {}
- (void)replaceRegion:(MTLRegion)region mipmapLevel:(NSUInteger)level slice:(NSUInteger)slice
            withBytes:(const void *)src bytesPerRow:(NSUInteger)stride bytesPerImage:(NSUInteger)size {}
- (id<MTLTexture>)newTextureViewWithPixelFormat:(MTLPixelFormat)format { return nil; }
- (id<MTLTexture>)newTextureViewWithPixelFormat:(MTLPixelFormat)format textureType:(MTLTextureType)type
                                         levels:(NSRange)levels slices:(NSRange)slices { return nil; }
- (id<MTLTexture>)newTextureViewWithPixelFormat:(MTLPixelFormat)format textureType:(MTLTextureType)type
                                         levels:(NSRange)levels slices:(NSRange)slices
                                        swizzle:(MTLTextureSwizzleChannels)swizzle { return nil; }
@end

static id<MTLArgumentEncoder> makeEncoder(void);
static BOOL argumentLayout(const nm_air_module_t *m) {
    if (m->arg_count!=2 || m->args[1].kind!=NM_ARG_THREAD_POSITION_IN_GRID) return NO;
    const nm_air_arg_t *a=m->args;
    if (!a->indirect_buffer || a->writable || a->buffer_index || a->buffer_size!=24 ||
        a->buffer_align!=8 || a->field_count!=4) return NO;
    unsigned offsets[]={0,8,16,20};
    for (unsigned i=0;i<4;i++)
        if (a->fields[i].id!=i || a->fields[i].offset!=offsets[i] ||
            a->fields[i].pointer!=(i<2) || a->fields[i].size!=(i<2 ? 8u : 4u)) return NO;
    return YES;
}
@implementation XeMTLFunction {
@public
    nm_air_module_t _air;
    BOOL _system;
    uint8_t _video;
    NSData *_bitcode, *_key, *_values;
    nm_specialization _spec;
}
- (id<MTLArgumentEncoder>)newArgumentEncoderWithBufferIndex:(NSUInteger)i {
    return !i && [self.name isEqual:@"arg_scale"] && argumentLayout(&_air) ? makeEncoder() : nil;
}
- (void)dealloc { nm_air_module_dispose(&_air); }
- (NSString *)name { return @(_air.kernel_name); }
- (MTLFunctionType)functionType {
    switch (_air.stage) {
        case NM_AIR_STAGE_KERNEL: return MTLFunctionTypeKernel;
        case NM_AIR_STAGE_VERTEX: return MTLFunctionTypeVertex;
        case NM_AIR_STAGE_UNKNOWN: return MTLFunctionTypeVisible;
        default: return MTLFunctionTypeFragment;
    }
}
- (NSInteger)patchControlPointCount { return 0; }
- (MTLPatchType)patchType { return MTLPatchTypeNone; }
- (NSArray<MTLAttribute *> *)stageInputAttributes { return nil; }
- (NSArray<MTLVertexAttribute *> *)vertexAttributes { return nil; }
@end


static NSData *digest(NSData *data) {
    if (!data) return nil;
    unsigned char bytes[CC_SHA256_DIGEST_LENGTH];
    CC_SHA256(data.bytes, (CC_LONG)data.length, bytes);
    return [NSData dataWithBytes:bytes length:sizeof(bytes)];
}

#include "Constants.inc"
@implementation XeMTLLibrary {
@public
    NSDictionary<NSString *, id<MTLFunction>> *_entries;
}
- (NSArray<NSString *> *)functionNames { return _entries.allKeys; }
- (id<MTLFunction>)newFunctionWithName:(NSString *)name { return name ? _entries[name] : nil; }
- (id<MTLFunction>)newFunctionWithName:(NSString *)name constantValues:(MTLFunctionConstantValues *)values
                                error:(NSError **)error {
    XeMTLFunction *fn = specialize((id)[self newFunctionWithName:name],values);
    if (!fn && error) *error = [NSError errorWithDomain:MTLLibraryErrorDomain
        code:MTLLibraryErrorCompileFailure userInfo:nil];
    return fn;
}
@end

#include "Cache.inc"
#include "air/direct.h"

#include "Visible.inc"
@implementation XeMTLComputePipelineState {
@public
    NSData *_code;
    NSUInteger _width;
    uint8_t _layers;
    BOOL _lu, _arguments, _array, _atomic, _ciBuffer, _ci, _mps;
    nm_intel_cs_binary_t *_kernel;
    XeMTLFunction *_entry;
    NSArray *_targets;
}
- (id<MTLFunctionHandle>)functionHandleWithFunction:(id<MTLFunction>)fn {
    if (!_targets || [_targets indexOfObjectIdenticalTo:fn]==NSNotFound) return nil;
    XeHandle *h=[XeHandle new];
    h.pipeline=self;
    h.function=(id)fn;
    return (id)h;
}
- (id<MTLVisibleFunctionTable>)newVisibleFunctionTableWithDescriptor:(MTLVisibleFunctionTableDescriptor *)d {
    if (!_entry || d.functionCount!=2) return nil;
    XeTable *table=[XeTable new];
    table.pipeline=self;
    return (id)table;
}
- (id<MTLVisibleFunctionTable>)visibleFunctionTableWithDescriptor:(MTLVisibleFunctionTableDescriptor *)d {
    return [self newVisibleFunctionTableWithDescriptor:d];
}
- (void)dealloc {
    if (_kernel) { nm_intel_cs_binary_dispose(_kernel); free(_kernel); }
}
- (NSUInteger)maxTotalThreadsPerThreadgroup { return 64; }
- (NSUInteger)staticThreadgroupMemoryLength { return _kernel ? _kernel->shared_bytes : 0; }
- (NSUInteger)threadExecutionWidth { return _width; }
- (NSData *)xeCode:(MTLFunctionType)s { return s == MTLFunctionTypeKernel ? _code : nil; }
- (NSUInteger)xeWidth:(MTLFunctionType)s { return s == MTLFunctionTypeKernel ? _width : 0; }
- (NSData *)xeHash:(MTLFunctionType)s { return digest([self xeCode:s]); }
@end

// Link before accepting the pipeline. A table permutation gets a separate
// binary so neither the entry-only cache nor another encoder can alias it.
static XeMTLComputePipelineState *linkVisible(XeMTLFunction *entry, XeMTLFunction *a, XeMTLFunction *b) {
    nm_air_module_t root=entry->_air, targets[]={a->_air,b->_air};
    root.visible=targets;
    root.visible_count=2;
    XeMTLComputePipelineState *state=[XeMTLComputePipelineState new];
    char error[256]={};
    nm_intel_cs_binary_t *k=state->_kernel=calloc(1,sizeof(*k));
    if (!k || !nm_compile_air_to_intel_cs(&root,64,k,error,sizeof(error)) ||
        k->num_buffers!=3 || k->shared_bytes || k->uses_barrier || !k->validated ||
        k->scratch_bytes || k->binary_size>4096) return nil;
    state->_width=k->simd_size;
    state->_code=[NSData dataWithBytes:k->binary length:k->binary_size];
    return state;
}

@implementation XeMTLRenderPipelineState {
@public
    NSData *_vertex, *_fragment;
    NSUInteger _fsWidth;
    nm_render_program *_program, *_resolve;
    MTLPixelFormat _format;
    NSData *_storage, *_archiveKey;
    struct intel_device_info *_dev;
    uint8_t _layers;
    uint8_t _video;
    BOOL _graph, _analytic, _array, _uniforms, _sky, _mrt, _stencil, _maskWrite, _hdr, _quartz;
}
- (void)dealloc {
    if (_resolve) { nm_render_dispose(_resolve); free(_resolve); }
    free(_dev);
    if (_program) { nm_render_dispose(_program); free(_program); }
}
- (NSUInteger)maxTotalThreadsPerThreadgroup { return 0; }
- (NSData *)xeCode:(MTLFunctionType)s {
    return s == MTLFunctionTypeVertex ? _vertex : s == MTLFunctionTypeFragment ? _fragment : nil;
}
- (NSUInteger)xeWidth:(MTLFunctionType)s {
    return s == MTLFunctionTypeVertex ? 8 : s == MTLFunctionTypeFragment ? _fsWidth : 0;
}
- (NSData *)xeHash:(MTLFunctionType)s { return digest([self xeCode:s]); }
@end

// Xcode emits contiguous, 16-byte padded Darwin wrappers. Verify the
// metallib HASH over each complete wrapper before decoding borrowed AIR.
static BOOL validSlices(const uint8_t *bytes, size_t length, const nm_metallib_t *lib, BOOL apple) {
    uint64_t offset, size;
    memcpy(&offset, bytes + 72, 8);
    memcpy(&size, bytes + 80, 8);
    if (offset > length || size > length - offset || (!apple && size != length - offset)) return NO;
    for (size_t i = 0; i < lib->function_count; ++i) {
        const nm_metallib_fn_t *fn = &lib->functions[i];
        if (size < 20 || fn->bitcode != bytes + offset + 20 || fn->bitcode_size > size - 20)
            return NO;
        size_t padded = (fn->bitcode_size + 35) & ~(size_t)15;
        if (padded > size || padded > UINT32_MAX) return NO;
        unsigned char hash[CC_SHA256_DIGEST_LENGTH];
        CC_SHA256(bytes + offset, (CC_LONG)padded, hash);
        if (memcmp(hash, fn->hash, sizeof(hash))) return NO;
        offset += padded;
        size -= padded;
    }
    return !size;
}

static id fail(NSError **error, NSString *domain, NSInteger code, NSString *message) {
    if (error) *error = [NSError errorWithDomain:domain code:code
                                       userInfo:@{NSLocalizedDescriptionKey:message}];
    return nil;
}

#include "Archive.inc"
#include "Commands.inc"

@implementation XeMTLDevice
#include "ArchiveDevice.inc"
#include "Async.inc"
+ (id<MTLDevice>)xeDeviceWithLiveTransport:(BOOL)live {
    const XeTransport *transport = live ? &XePrototype : &XeOffline;
    if (live && !transport->available()) return nil;
    XePrototypeDevice *device = [XePrototypeDevice new];
    device.transport = transport;
    return (id)device;
}
// _MTLDevice dealloc assumes initialized dispatch objects. Never allocate
// an uninitialized device on the offline path, even via +new or +alloc.
+ (instancetype)allocWithZone:(NSZone *)zone { return nil; }
+ (instancetype)deviceWithAcceleratorPort:(io_service_t)port {
    if (!MACH_PORT_VALID(port)) return nil;
    // +allocWithZone: keeps even valid ports offline.
    return [[self alloc] initWithAcceleratorPort:port];
}
- (instancetype)initWithAcceleratorPort:(io_service_t)port {
    return [super initWithAcceleratorPort:port];
}
- (NSString *)name { return @"Intel Xe-LPG (offline compiler)"; }
- (uint64_t)registryID { return [super registryID]; }
- (id<MTLCommandQueue>)newCommandQueue { return nil; }
#include "Fence.inc"
- (id<MTLLibrary>)newLibraryWithData:(dispatch_data_t)data error:(NSError **)error {
    return [XeMTLDevice xeNewLibraryWithData:data error:error];
}
- (id<MTLComputePipelineState>)newComputePipelineStateWithFunction:(id<MTLFunction>)fn error:(NSError **)error {
    return [XeMTLDevice xeNewComputePipelineStateWithFunction:fn error:error];
}
- (id<MTLRenderPipelineState>)newRenderPipelineStateWithDescriptor:(MTLRenderPipelineDescriptor *)desc error:(NSError **)error {
    return [XeMTLDevice render:desc device:self strict:NO error:error];
}

+ (id<MTLLibrary>)xeNewLibraryWithData:(dispatch_data_t)data error:(NSError **)error {
    const void *bytes = NULL;
    size_t length = 0;
    __attribute__((objc_precise_lifetime)) dispatch_data_t mapped =
        data ? dispatch_data_create_map(data, &bytes, &length) : nil;
    nm_metallib_t lib = {0};
    char msg[512] = "Invalid metallib";
    uint64_t declared = 0, offset = 0;
    if (mapped && length >= 88) {
        memcpy(&declared, (const char *)bytes + 16, 8);
        memcpy(&offset, (const char *)bytes + 24, 8);
    }
    NSMutableDictionary *entries = [NSMutableDictionary dictionary];
    // 25G342 SkyLight carries an additional NAME/debug section after AIR.
    // Admit only the exact system image here. Still verify all 31 slice hashes.
    static const uint8_t skyHash[] = {
        0x82,0xc3,0x92,0x11,0xaa,0xf9,0x13,0x62,0x3f,0x4c,0xb0,0x53,0x7f,0x55,0x07,0x80,
        0xfe,0x96,0x3b,0x34,0xc1,0xc0,0x5b,0x77,0x9b,0x9f,0xff,0x17,0xd2,0x23,0x8f,0x61};
    unsigned char hash[32];
    BOOL apple = mapped && length==557392 && CC_SHA256(bytes,(CC_LONG)length,hash) &&
                 !memcmp(hash,skyHash,sizeof(hash));
    // Only the pinned 25G342 system images may use the direct AIR reader.
    BOOL quartz = length == 160153248, ci = length == 388588;
    BOOL mps = length == 27828596;
    BOOL matrix = length == 3715112;
    unsigned video = 0;
    if (mapped && length <= UINT32_MAX) {
        static const char *const hashes[] = {
#include "yuv_hashes.inc"
        };
        char hex[65];
        CC_SHA256(bytes,(CC_LONG)length,hash);
        for (unsigned i=0;i<32;i++) snprintf(hex+2*i,3,"%02x",hash[i]);
        for (unsigned i=0;i<2;i++) if (!strcmp(hex,hashes[i])) video=i+1;
        matrix = matrix && !strcmp(hex,"fe7a0926935550242c73aa54686e4ab632d3cbca549365839803b1a880433dfc");
        quartz = quartz && !strcmp(hex,"923c8abd7fb5c8c4c875736175933e3237a9831ab1bba9b9b6d8c07e32e93d37");
        mps = mps && !strcmp(hex,"6b1262d2f465b27faec866cf3ff57cf04aa8efef544154cfcd09f9b3dffbbdc2");
        ci = ci && !strcmp(hex,"6c3f4e298a40cf0c842a90a6047c7ddb5098fde06ff57483a40cf21454dc9132");
    }
    BOOL ok = (quartz || ci || mps || matrix) ? direct(bytes,length,&lib) : mapped && declared == length && nm_metallib_parse(bytes, length, &lib, msg, sizeof(msg));
    if (ok && !quartz && !ci && !mps && !matrix) {
        uint32_t count;
        memcpy(&count, (const char *)bytes + offset, 4);
        ok = count == lib.function_count && validSlices(bytes, length, &lib, apple);
    }
    for (size_t i = 0; ok && i < lib.function_count; ++i) {
        const nm_metallib_fn_t *f = &lib.functions[i];
        NSString *name = @(f->name);
        if (apple && ![name isEqual:@"SimpleVertex"] && ![name isEqual:@"SimpleTextureFragment"]) continue;
        if (quartz && ![name isEqual:@"read_surf_vert"] && ![name isEqual:@"read_surf_frag"] &&
            ![name isEqual:@"glass_background_no_bleed_lph"] && ![name isEqual:@"glass_background_sdf_lph"]) continue;
        if (matrix && ![name isEqual:@"MPSMatrixLUColumnScale"]) continue;
        if (mps && ![name isEqual:@"batchNormSimpleBufferCopy"] && ![name isEqual:@"batchNormSimpleBufferFillFloat"]) continue;
        if (ci && ![name isEqual:@"convert_rgb8_to_rgba8_texture"] && ![name isEqual:@"convert_rgb8_to_rgba8_buffer"]) continue;
        XeMTLFunction *fn = [XeMTLFunction new];
        if (fn) fn->_system = quartz || ci || mps || matrix;
        ok = name.length && !entries[name] && (f->stage <= NM_AIR_STAGE_KERNEL || f->stage == NM_AIR_STAGE_UNKNOWN) && fn &&
             nm_air_bc_decode(f->bitcode, f->bitcode_size, f->name, &fn->_air, msg, sizeof(msg)) &&
             fn->_air.stage == f->stage;
        if (ok) {
            fn->_video = video;
            fn->_bitcode = [NSData dataWithBytes:f->bitcode length:f->bitcode_size];
            fn->_key = digest(fn->_bitcode);
            entries[name] = fn;
        }
    }
    nm_metallib_dispose(&lib);
    if (!ok) return fail(error, MTLLibraryErrorDomain, MTLLibraryErrorCompileFailure,
                         *msg ? ([NSString stringWithUTF8String:msg] ?: @"Invalid AIR") : @"Invalid metallib entry");
    XeMTLLibrary *library = [XeMTLLibrary new];
    library->_entries = [entries copy];
    return library;
}

+ (id<MTLComputePipelineState>)xeNewComputePipelineStateWithFunction:(id<MTLFunction>)fn error:(NSError **)error {
    nm_intel_cs_binary_t bin = {0};
    char msg[512] = "Expected Xe kernel";
    initCache();
    XeMTLFunction *kernel = (XeMTLFunction *)fn;
    if (![fn isMemberOfClass:XeMTLFunction.class] || fn.functionType != MTLFunctionTypeKernel)
        return fail(error, MTLLibraryErrorDomain, MTLLibraryErrorCompileFailure, @"Expected Xe kernel");
    nm_metallib_fn_t input = {.stage=NM_AIR_STAGE_KERNEL, .name=kernel->_air.kernel_name,
        .bitcode=kernel->_bitcode.bytes, .bitcode_size=kernel->_bitcode.length};
    unsigned layers=[fn.name isEqual:@"cube_write"] ? 6 : [fn.name isEqual:@"volume_write"] ? 8 : 0;
    BOOL array=layers || [fn.name isEqual:@"array_write"];
    BOOL arguments=[fn.name isEqual:@"arg_scale"] && argumentLayout(&kernel->_air);
    BOOL fc=[fn.name isEqual:@"specialize"] && kernel->_air.specialization;
    BOOL storage=array || [fn.name isEqual:@"write_2d"], reduce=[fn.name isEqual:@"slm_reduce"];
    BOOL ci=kernel->_system && [fn.name isEqual:@"convert_rgb8_to_rgba8_texture"];
    BOOL ciBuffer=kernel->_system && [fn.name isEqual:@"convert_rgb8_to_rgba8_buffer"];
    BOOL atomic=[fn.name isEqual:@"atomic_hist"];
    unsigned width=(storage || ci || ciBuffer || fc)?32:64;
    nm_isa_source source;
    if (!(computeCache ? nm_isa_get_specialized(kernel->_air.specialization,computeCache,&input,width,&bin,&source,msg,sizeof(msg)) :
          nm_compile_air_to_intel_cs(&kernel->_air,width,&bin,msg,sizeof(msg)))) {
        return fail(error, MTLLibraryErrorDomain, MTLLibraryErrorCompileFailure,
                    [NSString stringWithUTF8String:msg] ?: @"Compute compilation failed");
    }
    XeMTLComputePipelineState *state = [XeMTLComputePipelineState new];
    if (computeCache) printf("Compute ISA source=%d\n",source);
    state->_code = [NSData dataWithBytes:bin.binary length:bin.binary_size];
    state->_width = bin.simd_size;
    state->_atomic = atomic;
    state->_array = array; state->_layers=layers; state->_arguments=arguments;
    state->_ci = ci; state->_ciBuffer = ciBuffer;
    state->_lu = kernel->_system && [fn.name isEqual:@"MPSMatrixLUColumnScale"];
    state->_mps = kernel->_system && ([fn.name isEqual:@"batchNormSimpleBufferCopy"] || [fn.name isEqual:@"batchNormSimpleBufferFillFloat"]);
    if ((arguments || fc || [fn.name isEqual:@"simdgroup_ops"] || [fn.name isEqual:@"vec_add"] || reduce || storage || ci || ciBuffer || atomic || state->_mps || state->_lu) &&
        (reduce ? bin.shared_bytes==256 && bin.uses_barrier && bin.threads_per_tg>=2 :
                  !bin.shared_bytes && !bin.uses_barrier) && bin.num_buffers==(storage?0u:ci?2u:(fc || arguments)?1u:3u) && (state->_kernel = malloc(sizeof(bin))))
        *state->_kernel = bin;
    else nm_intel_cs_binary_dispose(&bin);
    return state;
}

+ (id<MTLRenderPipelineState>)xeNewRenderPipelineStateWithDescriptor:(MTLRenderPipelineDescriptor *)desc error:(NSError **)error {
    return [self render:desc device:nil strict:NO error:error];
}
+ (id<MTLRenderPipelineState>)render:(MTLRenderPipelineDescriptor *)desc device:(id)device strict:(BOOL)strict error:(NSError **)error {
    XeMTLFunction *vs = (XeMTLFunction *)desc.vertexFunction;
    XeMTLFunction *fs = (XeMTLFunction *)desc.fragmentFunction;
    if (![vs isMemberOfClass:XeMTLFunction.class] || ![fs isMemberOfClass:XeMTLFunction.class] ||
        vs.functionType != MTLFunctionTypeVertex || fs.functionType != MTLFunctionTypeFragment)
        return fail(error, MTLLibraryErrorDomain, MTLLibraryErrorCompileFailure, @"Expected vertex + fragment");
    MTLRenderPipelineColorAttachmentDescriptor *a = desc.colorAttachments[0];
    BOOL blend = a.blendingEnabled;
    unsigned video=vs->_video;
    if (video!=fs->_video || (video && (blend || ![vs.name isEqual:@"yuv_vs"] ||
        ![fs.name isEqual:@"yuv_fs"] || (a.pixelFormat!=MTLPixelFormatBGRA8Unorm &&
        a.pixelFormat!=MTLPixelFormatRGB10A2Unorm)))) return nil;
    BOOL hdr=[vs.name isEqual:@"hdr_vs"] && [fs.name isEqual:@"hdr_fs"];
    BOOL quartz=vs->_system && fs->_system && [vs.name isEqual:@"read_surf_vert"] && [fs.name isEqual:@"read_surf_frag"];
    if ((hdr != (a.pixelFormat==MTLPixelFormatRGBA16Float)) || (hdr && blend) ||
        (quartz && (!blend || a.pixelFormat!=MTLPixelFormatBGRA8Unorm))) return nil;
    unsigned layers=[vs.name isEqual:@"quad_vs"] ?
        ([fs.name isEqual:@"cube_fs"] ? 6 : [fs.name isEqual:@"volume_fs"] ? 8 : 0) : 0;
    BOOL array = layers || ([vs.name isEqual:@"array_vs"] && [fs.name isEqual:@"array_fs"]);
    if (array && ((!layers && !fs->_air.specialization) || blend || a.pixelFormat!=MTLPixelFormatBGRA8Unorm)) return nil;
    BOOL edge = [vs.name isEqual:@"edge_vs"] && [fs.name isEqual:@"edge_fs"];
    BOOL analytic=fs->_system && [vs.name isEqual:@"sdf_vs"] && [fs.name isEqual:@"glass_background_sdf_lph"];
    BOOL glass = analytic || (fs->_system && [vs.name isEqual:@"glass_vs"] &&
                 [fs.name isEqual:@"glass_background_no_bleed_lph"]);
    if (desc.rasterSampleCount != (edge ? 4u : 1u) ||
        ((edge || glass) && (blend || a.pixelFormat != MTLPixelFormatBGRA8Unorm ||
         a.writeMask != MTLColorWriteMaskAll || vs->_air.arg_count != 1 ||
         vs->_air.args[0].kind != NM_ARG_VERTEX_ID || fs->_air.color_count != 1 ||
         (edge && fs->_air.arg_count)))) return nil;
    BOOL sky=[vs.name isEqual:@"SimpleVertex"] && [fs.name isEqual:@"SimpleTextureFragment"];
    BOOL stencil=[vs.name isEqual:@"mask_vs"] && [fs.name isEqual:@"mask_fs"];
    if (stencil && (blend || a.pixelFormat!=MTLPixelFormatBGRA8Unorm ||
        (a.writeMask!=MTLColorWriteMaskNone && a.writeMask!=MTLColorWriteMaskAll))) return nil;
    BOOL mrt=[vs.name isEqual:@"primitives_vs"] && [fs.name isEqual:@"primitives_fs"];
    MTLRenderPipelineColorAttachmentDescriptor *b=desc.colorAttachments[1];
    if (desc.depthAttachmentPixelFormat!=(mrt?MTLPixelFormatDepth32Float:MTLPixelFormatInvalid) ||
        desc.stencilAttachmentPixelFormat != (stencil ? MTLPixelFormatStencil8 : MTLPixelFormatInvalid) || b.pixelFormat!=(mrt?MTLPixelFormatBGRA8Unorm:MTLPixelFormatInvalid) ||
        (mrt && (b.blendingEnabled || b.writeMask!=MTLColorWriteMaskAll || blend)) ||
        ((sky || mrt) && a.pixelFormat!=MTLPixelFormatBGRA8Unorm) || (sky && !blend)) return nil;
    for (unsigned i=2;i<8;i++) if (desc.colorAttachments[i].pixelFormat) return nil;
    if (blend && (a.sourceRGBBlendFactor != MTLBlendFactorSourceAlpha ||
        a.sourceAlphaBlendFactor != MTLBlendFactorSourceAlpha ||
        a.destinationRGBBlendFactor != MTLBlendFactorOneMinusSourceAlpha ||
        a.destinationAlphaBlendFactor != MTLBlendFactorOneMinusSourceAlpha ||
        a.rgbBlendOperation != MTLBlendOperationAdd || a.alphaBlendOperation != MTLBlendOperationAdd))
        return fail(error, MTLLibraryErrorDomain, MTLLibraryErrorCompileFailure, @"Unsupported blend factors");
    initCache();
    NSArray *identity = @[@4, @(NM_ISA_ABI), @(mrt), @(sky), vs->_key, fs->_key, vs.name, fs.name, @(a.pixelFormat),
                          @(blend), @(desc.rasterSampleCount), @(a.writeMask)];
    BOOL search=device && desc.binaryArchives.count;
    XeMTLRenderPipelineState *state = (search || strict) ? nil : [pipelines objectForKey:identity];
    if (state) return state;
    NSData *key = digest([NSPropertyListSerialization dataWithPropertyList:identity
        format:NSPropertyListBinaryFormat_v1_0 options:0 error:NULL]);
    NSData *record=search && !edge ? lookupArchive(desc.binaryArchives,key,device) : nil;
    if (strict && !record) return archiveMiss(error);
    char hex[65];
    for (unsigned i=0;i<32;i++) snprintf(hex+2*i,3,"%02x",((const uint8_t *)key.bytes)[i]);
    NSString *path = [directory stringByAppendingPathComponent:[@(hex) stringByAppendingString:@".render"]];
    state = [XeMTLRenderPipelineState new];
    state->_dev = calloc(1,sizeof(*state->_dev));
    nm_render_program p = {0};
    state->_archiveKey=key;
    BOOL disk = state->_dev && restore(record ?: readRecord(path),key,&p,state->_dev,&state->_storage);
    if (record && !disk) return archiveMiss(error);
    nm_air_module_t fragment = fs->_air;
    nm_air_arg_t args[7];
    if (glass) {
        if (fragment.arg_count != (analytic?6u:7u) || fragment.helper_count != (analytic?4u:1u) || vs->_air.varying_count != 2 ||
            fragment.args[0].kind != NM_ARG_POSITION) return nil;
        memcpy(args, fragment.args, fragment.arg_count*sizeof(*args));
        fragment.args = args;
        for (unsigned i = 0; i < 2; ++i) {
            if (args[1+i].kind != NM_ARG_VARYING || strcmp(vs->_air.outputs[i], args[1+i].semantic) ||
                ((!analytic || !i) && (args[3+i].kind != NM_ARG_TEXTURE || args[3+i].buffer_index != 3+i || args[3+i].writable)) ||
                args[(analytic?4:5)+i].kind != NM_ARG_BUFFER || args[(analytic?4:5)+i].buffer_index != (i ? 6u : 1u) ||
                args[(analytic?4:5)+i].writable) return nil;
            if (!analytic || !i) args[3+i].buffer_index = i;
        }
    }
    if (edge) {
        // Resolve is driver-owned, independent of the application's library.
        static const uint8_t bytes[] = {
#include "resolve.inc"
        };
        id<MTLLibrary> lib = [self xeNewLibraryWithData:dispatch_data_create(bytes, sizeof(bytes),
            NULL, DISPATCH_DATA_DESTRUCTOR_DEFAULT) error:error];
        XeMTLFunction *v = (id)[lib newFunctionWithName:@"resolve_vs"];
        XeMTLFunction *f = (id)[lib newFunctionWithName:@"resolve_fs"];
        nm_render_program *r = state->_resolve = calloc(1, sizeof(*r));
        if (!r || !v || !f || !nm_compile_render(&v->_air, &f->_air, r) || !r->sampled ||
            !r->vs.uses_vertexid || r->vs.uses_instanceid || !r->vs.base.urb_read_length ||
            r->vs.base.base.total_scratch || r->fs.base.total_scratch || r->fs.num_varying_inputs ||
            !r->fs.dispatch_16 || r->fs.prog_offset_16 >= r->fs.base.program_size ||
            r->fs.prog_offset_16 % 64 || r->vs.base.base.program_size > 4096 ||
            r->fs.base.program_size > 4096) return nil;
    }
    if ((!disk && !nm_compile_render_options(&vs->_air,&fragment,false,edge,glass || video,&p)) ||
        p.multisample != edge || p.dual_texture != (glass || video) ||
        (glass && p.fs.base.program_size != (analytic?64912u:30400u)) ||
        p.dev->pci_device_id != 0x7d55 || p.dev->platform != INTEL_PLATFORM_MTL_H ||
        p.vs.base.dispatch_mode != INTEL_DISPATCH_MODE_SIMD8 || !p.fs.dispatch_16) {
        nm_render_dispose(&p);
        return fail(error, MTLLibraryErrorDomain, MTLLibraryErrorCompileFailure, @"Unsupported Xe render pair");
    }
    // The fixed SBE layout in render_batch.h reads exactly two vec4 slots.
    if (!disk && !video && !array && !hdr && !quartz && (p.sampled || mrt)) {
        for (unsigned i=0; i<(sky || mrt ? 1u : 2u); i++) {
            if (p.vs.base.vue_map.varying_to_slot[VARYING_SLOT_VAR0+i] != (int)i+2 ||
                p.fs.urb_setup[VARYING_SLOT_VAR0+i] != (int)i || p.fs.flat_inputs ||
                !p.fs.barycentric_interp_modes) {
                nm_render_dispose(&p);
                return fail(error, MTLLibraryErrorDomain, MTLLibraryErrorCompileFailure, @"Unsupported VUE layout");
            }
        }
    }
    if (!disk) persist(path,key,&p);
    printf("Render ISA source=%s\n", record ? "archive" : disk ? "disk" : "compiled");
    state->_vertex = [NSData dataWithBytes:p.vs_code length:p.vs.base.base.program_size];
    state->_fragment = [NSData dataWithBytes:p.fs_code length:p.fs.base.program_size];
    state->_fsWidth = 16;
    state->_format = a.pixelFormat;
    state->_uniforms = [vs.name isEqual:@"composite_vs"] && [fs.name isEqual:@"composite_fs"];
    state->_stencil=stencil; state->_maskWrite=stencil && !a.writeMask;
    state->_layers=layers; state->_analytic=analytic;
    state->_array=array; state->_hdr=hdr; state->_quartz=quartz; state->_sky=sky; state->_mrt=mrt;
    state->_video=video;
    state->_graph=[vs.name isEqual:@"graph_vs"] && [fs.name isEqual:@"graph_fs"];
    BOOL textured = quartz || sky || state->_uniforms || ([vs.name isEqual:@"tex_vs"] && [fs.name isEqual:@"tex_fs"]);
    BOOL triangle = [vs.name isEqual:@"tri_vs"] && [fs.name isEqual:@"tri_fs"];
    if (((video && p.sampled) || (state->_graph && blend && p.sampled && a.pixelFormat==MTLPixelFormatRGB10A2Unorm) || (array && p.sampled) || (glass && p.sampled) || (edge && !p.sampled) || (hdr && p.sampled) || ((triangle || mrt || stencil) && !blend && !p.sampled) || (textured && blend && p.sampled &&
          a.pixelFormat == MTLPixelFormatBGRA8Unorm)) &&
        (stencil || a.writeMask == MTLColorWriteMaskAll) && (state->_program = malloc(sizeof(p)))) *state->_program = p;
    else nm_render_dispose(&p);
    if (!record) [pipelines setObject:state forKey:identity];
    return state;
}
@end
