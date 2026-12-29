// SPDX-License-Identifier: MIT
#import "Offline.h"
#import <objc/runtime.h>

static char xeDeviceKey;
static id xeOwned(id object,id device) {
    if (object && device) objc_setAssociatedObject(object,&xeDeviceKey,device,OBJC_ASSOCIATION_RETAIN_NONATOMIC);
    return object;
}
#import <IOSurface/IOSurface.h>
#include "XeTransport.h"
#include "Surface.h"
#import <CommonCrypto/CommonDigest.h>
#import <IOKit/IOKitLib.h>

// Non-fragile ObjC ABI. No access to private ivars. verify_metal.m checks
// the real superclass chain and method encodings in the running DSC.
@interface _MTLDevice : NSObject
@end
@interface MTLIOAccelDevice : _MTLDevice <MTLDevice>
- (instancetype)initWithAcceleratorPort:(io_service_t)port;
- (NSString *)name;
- (uint64_t)registryID;
- (id<MTLCommandQueue>)newCommandQueue;
- (id<MTLFence>)newFence;
@end

#ifdef XE_PROTOTYPE_TESTS
@interface XeMTLDevice : MTLIOAccelDevice <MTLDevice, XeCompiler, XeDeviceFactory>
+ (instancetype)deviceWithAcceleratorPort:(io_service_t)port;
+ (id<MTLRenderPipelineState>)render:(MTLRenderPipelineDescriptor *)desc device:(id)device strict:(BOOL)strict error:(NSError **)error;
#else
@interface XeMTLDevice : MTLIOAccelDevice <MTLDevice>
+ (instancetype)deviceWithAcceleratorPort:(io_service_t)port;
+ (id<MTLLibrary>)xeNewLibraryWithData:(dispatch_data_t)data error:(NSError **)error;
#endif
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

#ifdef XE_PROTOTYPE_TESTS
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
#endif
@implementation XeMTLFunction {
@public
    nm_air_module_t _air;
    NSData *_bitcode, *_key, *_values;
    nm_specialization _spec;
}
- (id<MTLDevice>)device { return objc_getAssociatedObject(self,&xeDeviceKey); }
- (id<MTLArgumentEncoder>)newArgumentEncoderWithBufferIndex:(NSUInteger)i {
#ifdef XE_PROTOTYPE_TESTS
    if (!i && argumentLayout(&_air)) return makeEncoder();
#endif
    // Live pipeline reflection rejects indirect buffers. MTLFunction requires a nonnull encoder.
    NSString *reason=[NSString stringWithFormat:@"No supported argument buffer at index %lu", (unsigned long)i];
    @throw [NSException exceptionWithName:NSInvalidArgumentException reason:reason userInfo:nil];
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
    NSDictionary<NSString *, NSNumber *> *_entries;
    dispatch_data_t _image;
    nm_metallib_t _lib;
}
- (void)dealloc {
    nm_metallib_dispose(&_lib);
}
- (id<MTLDevice>)device { return objc_getAssociatedObject(self,&xeDeviceKey); }
- (NSArray<NSString *> *)functionNames { return _entries.allKeys; }
- (id<MTLFunction>)newFunctionWithName:(NSString *)name {
    NSNumber *index=name ? _entries[name] : nil;
    if (!index) return nil;
    const nm_metallib_fn_t *f=_lib.functions+index.unsignedIntegerValue;
    XeMTLFunction *fn=[XeMTLFunction new];
    char msg[512]={0};
    fn->_bitcode=[NSData dataWithBytes:f->bitcode length:f->bitcode_size];
    if (!nm_air_bc_decode(fn->_bitcode.bytes,fn->_bitcode.length,f->name,&fn->_air,msg,sizeof(msg)) ||
        fn->_air.stage!=f->stage) return nil;
    fn->_key=digest(fn->_bitcode);
    return xeOwned(fn,self.device);
}
- (id<MTLFunction>)newFunctionWithName:(NSString *)name constantValues:(MTLFunctionConstantValues *)values
                                error:(NSError **)error {
    XeMTLFunction *fn = specialize((id)[self newFunctionWithName:name],values);
    if (!fn && error) *error = [NSError errorWithDomain:MTLLibraryErrorDomain
        code:MTLLibraryErrorCompileFailure userInfo:nil];
    return xeOwned(fn,self.device);
}
@end

#ifdef XE_PROTOTYPE_TESTS
#include "Cache.inc"
#endif
#include "air/direct.h"

#include "Visible.inc"
@implementation XeMTLComputePipelineState {
@public
    NSData *_code;
    NSUInteger _width;
    uint8_t _layers;
    BOOL _lu, _arguments, _array, _atomic, _ciBuffer, _ci, _mps;
    nm_pipeline *_generic;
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
    if (_generic) { nm_pipeline_free(_generic); free(_generic); }
    if (_kernel) { nm_intel_cs_binary_dispose(_kernel); free(_kernel); }
}
- (id<MTLDevice>)device { return objc_getAssociatedObject(self,&xeDeviceKey); }
- (NSUInteger)maxTotalThreadsPerThreadgroup {
    return _generic && self.device ? MIN(_generic->reflection.max_threads,self.device.maxThreadsPerThreadgroup.width) : 64;
}
- (NSUInteger)staticThreadgroupMemoryLength { return _generic ? _generic->reflection.slm : _kernel ? _kernel->shared_bytes : 0; }
- (NSUInteger)threadExecutionWidth { return _width; }
- (NSData *)xeCode:(MTLFunctionType)s { return s == MTLFunctionTypeKernel ? _code : nil; }
- (NSUInteger)xeWidth:(MTLFunctionType)s { return s == MTLFunctionTypeKernel ? _width : 0; }
- (NSData *)xeHash:(MTLFunctionType)s { return digest([self xeCode:s]); }
@end

#ifdef XE_PROTOTYPE_TESTS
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

#endif
@implementation XeMTLRenderPipelineState {
@public
    NSData *_vertex, *_fragment;
    NSUInteger _fsWidth;
    nm_pipeline *_generic;
    nm_blend _targets[4];
    MTLPixelFormat _formats[4];
    nm_render_program *_program, *_resolve;
    MTLPixelFormat _format;
    NSData *_storage, *_archiveKey;
    struct intel_device_info *_dev;
    uint8_t _layers;
    uint8_t _video;
    BOOL _graph, _analytic, _array, _uniforms, _sky, _mrt, _stencil, _maskWrite, _hdr, _quartz;
}
- (void)dealloc {
    if (_generic) { nm_pipeline_free(_generic); free(_generic); }
    if (_resolve) { nm_render_dispose(_resolve); free(_resolve); }
    free(_dev);
    if (_program) { nm_render_dispose(_program); free(_program); }
}
- (id<MTLDevice>)device { return objc_getAssociatedObject(self,&xeDeviceKey); }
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
static BOOL validSlices(const uint8_t *bytes, size_t length, const nm_metallib_t *lib) {
    uint64_t offset, size;
    memcpy(&offset, bytes + 72, 8);
    memcpy(&size, bytes + 80, 8);
    if (offset > length || size > length - offset) return NO;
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

#include "Sampler.inc"
#ifdef XE_PROTOTYPE_TESTS
#include "Layout.inc"
#include "Archive.inc"
#include "Commands.inc"
#endif

#include "ReflectedPipeline.inc"
#include "LiveResources.inc"
#include "LivePackets.inc"
#include "LiveCommands.inc"
#include "LiveEncoders.inc"
#include "LiveSubmit.inc"
@implementation XeMTLDevice
#include "LivePipelineAPI.inc"
#ifdef XE_PROTOTYPE_TESTS
+ (id<MTLDevice>)xeDeviceWithLiveTransport:(BOOL)live {
    const XeTransport *transport = live ? &XePrototype : &XeOffline;
    if (live && !transport->available()) return nil;
    XePrototypeDevice *device = [XePrototypeDevice new];
    device.transport = transport;
    return (id)device;
}
#include "Fence.inc"
#endif
#include "LiveDevice.inc"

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
    BOOL fat=mapped && length>=8 && be32(bytes)==0xcafebabe;
    BOOL ok=fat ? direct(bytes,length,&lib) :
        mapped && length>=88 && declared==length && offset<=length-4 &&
        nm_metallib_parse(bytes,length,&lib,msg,sizeof(msg));
    if (ok && !fat) {
        uint32_t count;
        memcpy(&count,(const char *)bytes+offset,4);
        ok=count==lib.function_count && validSlices(bytes,length,&lib);
    }
    // Index the direct AIR slice only. Unrelated framework entries may use
    // instructions unsupported by this compiler. Decode on function lookup.
    for (size_t i=0;ok && i<lib.function_count;i++) {
        NSString *name=[NSString stringWithUTF8String:lib.functions[i].name];
        ok=name.length && !entries[name];
        if (ok) entries[name]=@(i);
    }
    if (!ok) nm_metallib_dispose(&lib);
    if (!ok) return fail(error, MTLLibraryErrorDomain, MTLLibraryErrorCompileFailure,
                         *msg ? ([NSString stringWithUTF8String:msg] ?: @"Invalid AIR") : @"Invalid metallib entry");
    XeMTLLibrary *library = [XeMTLLibrary new];
    library->_image=mapped; library->_lib=lib;
    library->_entries = [entries copy];
    return library;
}

#ifdef XE_PROTOTYPE_TESTS
+ (id<MTLComputePipelineState>)xeNewComputePipelineStateWithFunction:(id<MTLFunction>)fn error:(NSError **)error {
    nm_intel_cs_binary_t bin = {0};
    char msg[512] = "Expected Xe kernel";
    initCache();
    XeMTLFunction *kernel = (XeMTLFunction *)fn;
    if (![fn isMemberOfClass:XeMTLFunction.class] || fn.functionType != MTLFunctionTypeKernel)
        return fail(error, MTLLibraryErrorDomain, MTLLibraryErrorCompileFailure, @"Expected Xe kernel");
    nm_metallib_fn_t input = {.stage=NM_AIR_STAGE_KERNEL, .name=kernel->_air.kernel_name,
        .bitcode=kernel->_bitcode.bytes, .bitcode_size=kernel->_bitcode.length};
    const nm_air_module_t *m=&kernel->_air;
    BOOL storage=m->arg_count==2 && argAt(m,0,NM_ARG_TEXTURE,0) && m->args[0].writable &&
        argAt(m,1,NM_ARG_THREAD_POSITION_IN_GRID,0);
    unsigned dimension=storage ? m->args[0].dimension : NM_UNKNOWN;
    unsigned layers=dimension==NM_CUBE ? 6 : dimension==NM_3D ? 8 : 0;
    BOOL array=layers || dimension==NM_ARRAY;
    BOOL arguments=argumentLayout(m), fc=constantABI(m);
    BOOL sparse=bufferAt(m,0,0,4,NO) && bufferAt(m,1,2,4,YES);
    BOOL reduce=sparse && m->arg_count==4 && argAt(m,2,NM_ARG_THREAD_POSITION_IN_THREADGROUP,0) &&
        argAt(m,3,NM_ARG_THREADGROUP_POSITION_IN_GRID,0);
    BOOL atomic=sparse && m->arg_count==3 && argAt(m,2,NM_ARG_THREAD_POSITION_IN_GRID,0);
    BOOL grid=m->arg_count==4 && argAt(m,3,NM_ARG_THREAD_POSITION_IN_GRID,0);
    BOOL convert=grid && bufferAt(m,0,0,12,NO) && bufferAt(m,1,1,16,YES);
    BOOL ci=convert && argAt(m,2,NM_ARG_TEXTURE,0) && m->args[2].writable;
    BOOL ciBuffer=convert && bufferAt(m,2,2,16,YES);
    BOOL inPlace=grid && bufferAt(m,0,0,4,YES) && bufferAt(m,1,1,4,NO);
    BOOL lu=inPlace && bufferAt(m,2,2,12,NO), mps=inPlace && bufferAt(m,2,2,2,NO);
    BOOL fixed=arguments || fc || reduce || storage || ci || ciBuffer || atomic || lu || mps || vectorABI(m);
    if (!fixed) {
        XeMTLComputePipelineState *state=[XeMTLComputePipelineState new];
        nm_pipeline *p=state->_generic=calloc(1,sizeof(*p));
        if (!p || nm_link(p,&kernel->_air,NULL,NULL,false,false,32)!=NM_OK)
            return fail(error,MTLLibraryErrorDomain,MTLLibraryErrorCompileFailure,@"Unsupported reflected compute pipeline");
        state->_width=p->reflection.simd;
        state->_code=[NSData dataWithBytes:p->cs.binary length:p->cs.binary_size];
        return state;
    }
    unsigned width=(storage || ci || ciBuffer || fc)?32:64;
    nm_isa_cache *cache = computeCache;
    nm_isa_source source = NM_COMPILED;
    if (!(cache ? nm_isa_get_specialized(kernel->_air.specialization,cache,&input,width,&bin,&source,msg,sizeof(msg)) :
          nm_compile_air_to_intel_cs(&kernel->_air,width,&bin,msg,sizeof(msg)))) {
        return fail(error, MTLLibraryErrorDomain, MTLLibraryErrorCompileFailure,
                    [NSString stringWithUTF8String:msg] ?: @"Compute compilation failed");
    }
    XeMTLComputePipelineState *state = [XeMTLComputePipelineState new];
    if (cache) printf("Compute ISA source=%d\n",source);
    state->_code = [NSData dataWithBytes:bin.binary length:bin.binary_size];
    state->_width = bin.simd_size;
    state->_atomic = atomic;
    state->_array = array; state->_layers=layers; state->_arguments=arguments;
    state->_ci = ci; state->_ciBuffer = ciBuffer;
    state->_lu=lu; state->_mps=mps;
    if ((reduce ? bin.shared_bytes==256 && bin.uses_barrier && bin.threads_per_tg>=2 :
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
    const nm_air_module_t *v=&vs->_air,*f=&fs->_air;
    BOOL attributes=NO;
    for (unsigned i=0;i<16;i++) attributes|=desc.vertexDescriptor.attributes[i].format!=MTLVertexFormatInvalid;
    BOOL vertexID=v->arg_count==1 && argAt(v,0,NM_ARG_VERTEX_ID,0);
    BOOL position=argAt(f,0,NM_ARG_POSITION,0);
    BOOL pair=vertexID && position && v->varying_count==2 && argAt(f,3,NM_ARG_TEXTURE,0) &&
        argAt(f,4,NM_ARG_SAMPLER,0) && f->arg_count==5;
    BOOL uniforms=v->arg_count==2 && bufferAt(v,1,0,32,NO) && f->arg_count==6 &&
        bufferAt(f,5,1,16,NO) && argAt(f,3,NM_ARG_TEXTURE,0);
    BOOL triangle=vertexID && !v->varying_count && position && f->arg_count==1;
    BOOL video=vertexID && position && f->arg_count==4 && argAt(f,1,NM_ARG_TEXTURE,0) &&
        argAt(f,2,NM_ARG_TEXTURE,1) && argAt(f,3,NM_ARG_SAMPLER,0);
    BOOL sample=vertexID && position && f->arg_count==3 && argAt(f,1,NM_ARG_TEXTURE,0) &&
        argAt(f,2,NM_ARG_SAMPLER,0);
    unsigned dimension=sample ? f->args[1].dimension : NM_UNKNOWN;
    BOOL hdr=sample && a.pixelFormat==MTLPixelFormatRGBA16Float;
    BOOL quartz=vertexID && position && blend && f->arg_count==3 &&
        bufferAt(f,1,0,4,NO) && argAt(f,2,NM_ARG_TEXTURE,0);
    unsigned layers=dimension==NM_CUBE ? 6 : dimension==NM_3D ? 8 : 0;
    BOOL array=layers || dimension==NM_ARRAY;
    BOOL edge=vertexID && !f->arg_count && !desc.stencilAttachmentPixelFormat;
    BOOL analytic=argAt(f,3,NM_ARG_TEXTURE,3) && bufferAt(f,4,1,272,NO);
    BOOL glass=analytic || (argAt(f,3,NM_ARG_TEXTURE,3) && argAt(f,4,NM_ARG_TEXTURE,4) && bufferAt(f,5,1,224,NO));
    BOOL sky=argAt(v,0,NM_ARG_ATTRIBUTE,0) && bufferAt(v,2,1,64,NO) &&
        f->arg_count==4 && argAt(f,2,NM_ARG_TEXTURE,0) && argAt(f,3,NM_ARG_SAMPLER,0);
    BOOL stencil=desc.stencilAttachmentPixelFormat==MTLPixelFormatStencil8;
    BOOL mrt=f->color_count==2 && argAt(v,1,NM_ARG_INSTANCE_ID,0);
    if (attributes || (f->color_count>1 && (!mrt || blend || desc.colorAttachments[1].blendingEnabled)) || !(pair || uniforms || triangle || video || hdr || quartz || array ||
                        edge || glass || sky || stencil || mrt)) {
        if (strict || desc.binaryArchives.count) return archiveMiss(error);
        return reflectedRender(desc,vs,fs,error);
    }
    if (video && (blend || (a.pixelFormat!=MTLPixelFormatBGRA8Unorm &&
        a.pixelFormat!=MTLPixelFormatRGB10A2Unorm))) return nil;
    if ((hdr != (a.pixelFormat==MTLPixelFormatRGBA16Float)) || (hdr && blend) ||
        (quartz && a.pixelFormat!=MTLPixelFormatBGRA8Unorm)) return nil;
    if (array && ((!layers && !fs->_air.specialization) || blend || a.pixelFormat!=MTLPixelFormatBGRA8Unorm)) return nil;
    if (desc.rasterSampleCount != (edge ? 4u : 1u) ||
        ((edge || glass) && (blend || a.pixelFormat != MTLPixelFormatBGRA8Unorm ||
         a.writeMask != MTLColorWriteMaskAll || vs->_air.arg_count != 1 ||
         vs->_air.args[0].kind != NM_ARG_VERTEX_ID || fs->_air.color_count != 1 ||
         (edge && fs->_air.arg_count)))) return nil;
    if (stencil && (blend || a.pixelFormat!=MTLPixelFormatBGRA8Unorm ||
        (a.writeMask!=MTLColorWriteMaskNone && a.writeMask!=MTLColorWriteMaskAll))) return nil;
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
    state->_uniforms=uniforms;
    state->_stencil=stencil; state->_maskWrite=stencil && !a.writeMask;
    state->_layers=layers; state->_analytic=analytic;
    state->_array=array; state->_hdr=hdr; state->_quartz=quartz; state->_sky=sky; state->_mrt=mrt;
    state->_video=video;
    state->_graph=pair && a.pixelFormat==MTLPixelFormatRGB10A2Unorm;
    BOOL textured = quartz || sky || state->_uniforms || pair;
    if (((video && p.sampled) || (state->_graph && blend && p.sampled && a.pixelFormat==MTLPixelFormatRGB10A2Unorm) || (array && p.sampled) || (glass && p.sampled) || (edge && !p.sampled) || (hdr && p.sampled) || ((triangle || mrt || stencil) && !blend && !p.sampled) || (textured && blend && p.sampled &&
          a.pixelFormat == MTLPixelFormatBGRA8Unorm)) &&
        (stencil || a.writeMask == MTLColorWriteMaskAll) && (state->_program = malloc(sizeof(p)))) *state->_program = p;
    else nm_render_dispose(&p);
    if (!record) [pipelines setObject:state forKey:identity];
    return state;
}
#endif
@end
