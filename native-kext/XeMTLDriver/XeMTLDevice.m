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

@implementation XeMTLLibrary {
@public
    NSDictionary<NSString *, id<MTLFunction>> *_entries;
}
- (NSArray<NSString *> *)functionNames { return _entries.allKeys; }
- (id<MTLFunction>)newFunctionWithName:(NSString *)name { return name ? _entries[name] : nil; }
@end

@implementation XeMTLFunction {
@public
    nm_air_module_t _air;
}
- (void)dealloc { nm_air_module_dispose(&_air); }
- (NSString *)name { return @(_air.kernel_name); }
- (MTLFunctionType)functionType {
    switch (_air.stage) {
        case NM_AIR_STAGE_KERNEL: return MTLFunctionTypeKernel;
        case NM_AIR_STAGE_VERTEX: return MTLFunctionTypeVertex;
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

@implementation XeMTLComputePipelineState {
@public
    NSData *_code;
    NSUInteger _width;
    nm_intel_cs_binary_t *_kernel;
}
- (void)dealloc {
    if (_kernel) { nm_intel_cs_binary_dispose(_kernel); free(_kernel); }
}
- (NSUInteger)maxTotalThreadsPerThreadgroup { return 64; }
- (NSUInteger)staticThreadgroupMemoryLength { return 0; }
- (NSUInteger)threadExecutionWidth { return _width; }
- (NSData *)xeCode:(MTLFunctionType)s { return s == MTLFunctionTypeKernel ? _code : nil; }
- (NSUInteger)xeWidth:(MTLFunctionType)s { return s == MTLFunctionTypeKernel ? _width : 0; }
- (NSData *)xeHash:(MTLFunctionType)s { return digest([self xeCode:s]); }
@end

@implementation XeMTLRenderPipelineState {
@public
    NSData *_vertex, *_fragment;
    NSUInteger _fsWidth;
    nm_render_program *_program;
    MTLPixelFormat _format;
}
- (void)dealloc {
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
static BOOL validSlices(const uint8_t *bytes, size_t length, const nm_metallib_t *lib) {
    uint64_t offset, size;
    memcpy(&offset, bytes + 72, 8);
    memcpy(&size, bytes + 80, 8);
    if (offset > length || size != length - offset) return NO;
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

#include "Commands.inc"

@implementation XeMTLDevice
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
- (id<MTLFence>)newFence { return nil; }
- (id<MTLLibrary>)newLibraryWithData:(dispatch_data_t)data error:(NSError **)error {
    return [XeMTLDevice xeNewLibraryWithData:data error:error];
}
- (id<MTLComputePipelineState>)newComputePipelineStateWithFunction:(id<MTLFunction>)fn error:(NSError **)error {
    return [XeMTLDevice xeNewComputePipelineStateWithFunction:fn error:error];
}
- (id<MTLRenderPipelineState>)newRenderPipelineStateWithDescriptor:(MTLRenderPipelineDescriptor *)desc error:(NSError **)error {
    return [XeMTLDevice xeNewRenderPipelineStateWithDescriptor:desc error:error];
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
    BOOL ok = mapped && declared == length && nm_metallib_parse(bytes, length, &lib, msg, sizeof(msg));
    if (ok) {
        uint32_t count;
        memcpy(&count, (const char *)bytes + offset, 4);
        ok = count == lib.function_count && validSlices(bytes, length, &lib);
    }
    for (size_t i = 0; ok && i < lib.function_count; ++i) {
        const nm_metallib_fn_t *f = &lib.functions[i];
        NSString *name = @(f->name);
        XeMTLFunction *fn = [XeMTLFunction new];
        ok = name.length && !entries[name] && f->stage <= NM_AIR_STAGE_KERNEL && fn &&
             nm_air_bc_decode(f->bitcode, f->bitcode_size, f->name, &fn->_air, msg, sizeof(msg)) &&
             fn->_air.stage == f->stage;
        if (ok) entries[name] = fn;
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
    if (![fn isMemberOfClass:XeMTLFunction.class] || fn.functionType != MTLFunctionTypeKernel ||
        !nm_compile_air_to_intel_cs(&((XeMTLFunction *)fn)->_air, 64, &bin, msg, sizeof(msg))) {
        return fail(error, MTLLibraryErrorDomain, MTLLibraryErrorCompileFailure,
                    [NSString stringWithUTF8String:msg] ?: @"Compute compilation failed");
    }
    XeMTLComputePipelineState *state = [XeMTLComputePipelineState new];
    state->_code = [NSData dataWithBytes:bin.binary length:bin.binary_size];
    state->_width = bin.simd_size;
    if ([fn.name isEqualToString:@"vec_add"] && (state->_kernel = malloc(sizeof(bin))))
        *state->_kernel = bin;
    else nm_intel_cs_binary_dispose(&bin);
    return state;
}

+ (id<MTLRenderPipelineState>)xeNewRenderPipelineStateWithDescriptor:(MTLRenderPipelineDescriptor *)desc error:(NSError **)error {
    XeMTLFunction *vs = (XeMTLFunction *)desc.vertexFunction;
    XeMTLFunction *fs = (XeMTLFunction *)desc.fragmentFunction;
    nm_render_program p = {0};
    if (![vs isMemberOfClass:XeMTLFunction.class] || ![fs isMemberOfClass:XeMTLFunction.class] ||
        vs.functionType != MTLFunctionTypeVertex || fs.functionType != MTLFunctionTypeFragment ||
        !nm_compile_render(&vs->_air, &fs->_air, &p) ||
        p.dev->pci_device_id != 0x7d55 || p.dev->platform != INTEL_PLATFORM_MTL_H ||
        p.vs.base.dispatch_mode != INTEL_DISPATCH_MODE_SIMD8 || !p.fs.dispatch_16) {
        nm_render_dispose(&p);
        return fail(error, MTLLibraryErrorDomain, MTLLibraryErrorCompileFailure, @"Unsupported Xe render pair");
    }
    XeMTLRenderPipelineState *state = [XeMTLRenderPipelineState new];
    state->_vertex = [NSData dataWithBytes:p.vs_code length:p.vs.base.base.program_size];
    state->_fragment = [NSData dataWithBytes:p.fs_code length:p.fs.base.program_size];
    state->_fsWidth = 16;
    state->_format = desc.colorAttachments[0].pixelFormat;
    if ([vs.name isEqualToString:@"tri_vs"] && [fs.name isEqualToString:@"tri_fs"] &&
        !desc.colorAttachments[0].blendingEnabled && desc.rasterSampleCount == 1 &&
        desc.colorAttachments[0].writeMask == MTLColorWriteMaskAll &&
        (state->_program = malloc(sizeof(p)))) *state->_program = p;
    else nm_render_dispose(&p);
    return state;
}
@end
