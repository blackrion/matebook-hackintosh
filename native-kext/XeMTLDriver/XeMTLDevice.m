// SPDX-License-Identifier: MIT
#import "../abi/25G342/MetalSPI.h"
#import "Offline.h"
#import <objc/runtime.h>

static char xeDeviceKey;
static id xeOwned(id object,id device) {
    if (object && device) objc_setAssociatedObject(object,&xeDeviceKey,device,OBJC_ASSOCIATION_RETAIN_NONATOMIC);
    return object;
}
#import <IOSurface/IOSurface.h>
#include "xe_submit/generic_encoder.h"
#import <CommonCrypto/CommonDigest.h>
#import <IOKit/IOKitLib.h>

// Non-fragile ObjC ABI. No access to private ivars. verify_metal.m checks
// the real superclass chain and method encodings in the running DSC.
@interface _MTLDevice : NSObject <MTLDevice, MTLDeviceSPI>
@end
@interface MTLIOAccelDevice : _MTLDevice <MTLDevice, MTLDeviceSPI>
- (instancetype)initWithAcceleratorPort:(io_service_t)port;
- (NSString *)name;
- (uint64_t)registryID;
- (id<MTLCommandQueue>)newCommandQueue;
- (id<MTLFence>)newFence;
@end

@interface XeMTLDevice : MTLIOAccelDevice <MTLDevice, MTLDeviceSPI, MPSPlugin>
+ (instancetype)deviceWithAcceleratorPort:(io_service_t)port;
+ (id<MTLLibrary>)xeNewLibraryWithData:(dispatch_data_t)data error:(NSError **)error;
@end

@interface _MTLObjectWithLabel : NSObject @end
@interface _MTLAllocation : _MTLObjectWithLabel @end
@interface _MTLResource : _MTLAllocation <MTLResource, MTLResourceSPI> @end
@interface MTLIOAccelResource : _MTLResource <MTLResource, MTLResourceSPI> @end
@interface _MTLCommandQueue : _MTLObjectWithLabel <MTLCommandQueue, MTLCommandQueueSPI> @end
@interface _MTLCommandBuffer : _MTLObjectWithLabel <MTLCommandBuffer, MTLCommandBufferSPI> @end

#define XE_METAL_CLASS(base, parent, api, child) \
    @interface base : parent <api> @end \
    @interface child : base <api> @end

#define XE_METAL_SPI_CLASS(base, parent, api, spi, child) \
    @interface base : parent <api, spi> @end \
    @interface child : base <api, spi> @end

@interface MTLIOAccelCommandQueue : _MTLCommandQueue <MTLCommandQueue, MTLCommandQueueSPI> @end
@interface MTLIOAccelCommandBuffer : _MTLCommandBuffer <MTLCommandBuffer, MTLCommandBufferSPI> @end
@interface MTLIOAccelBuffer : MTLIOAccelResource <MTLBuffer, MTLBufferSPI> @end
@interface MTLIOAccelTexture : MTLIOAccelResource <MTLTexture, MTLTextureSPI, MTLTextureImplementation> @end
XE_METAL_CLASS(_MTLLibrary, _MTLObjectWithLabel, MTLLibrary, XeMTLLibrary)
XE_METAL_CLASS(_MTLFunction, _MTLObjectWithLabel, MTLFunction, XeMTLFunction)
XE_METAL_SPI_CLASS(_MTLComputePipelineState, _MTLAllocation, MTLComputePipelineState, MTLComputePipelineStateSPI, XeMTLComputePipelineState)
XE_METAL_SPI_CLASS(_MTLRenderPipelineState, _MTLAllocation, MTLRenderPipelineState, MTLRenderPipelineStateSPI, XeMTLRenderPipelineState)
#undef XE_METAL_SPI_CLASS
#undef XE_METAL_CLASS

@implementation XeMTLFunction {
@public
    nm_air_module_t _air;
    NSData *_bitcode, *_key, *_values;
    nm_specialization _spec;
}
- (id<MTLDevice>)device { return objc_getAssociatedObject(self,&xeDeviceKey); }
- (id<MTLArgumentEncoder>)newArgumentEncoderWithBufferIndex:(NSUInteger)i {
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

#include "air/direct.h"

#include "Visible.inc"
@implementation XeMTLComputePipelineState {
@public
    NSUInteger _width;
    nm_pipeline *_generic;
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
}
- (id<MTLDevice>)device { return objc_getAssociatedObject(self,&xeDeviceKey); }
- (NSUInteger)maxTotalThreadsPerThreadgroup {
    return _generic && self.device ? MIN(_generic->reflection.max_threads,self.device.maxThreadsPerThreadgroup.width) : 64;
}
- (NSUInteger)staticThreadgroupMemoryLength { return _generic ? _generic->reflection.slm : 0; }
- (NSUInteger)threadExecutionWidth { return _width; }
@end

@implementation XeMTLRenderPipelineState {
@public
    nm_pipeline *_generic;
}
- (void)dealloc {
    if (_generic) { nm_pipeline_free(_generic); free(_generic); }
}
- (id<MTLDevice>)device { return objc_getAssociatedObject(self,&xeDeviceKey); }
- (NSUInteger)maxTotalThreadsPerThreadgroup { return 0; }
- (id)newVertexShaderDebugInfo { return nil; }
- (id)newFragmentShaderDebugInfo { return nil; }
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

#include "ReflectedPipeline.inc"
#include "LiveResources.inc"
#include "LivePackets.inc"
#include "LiveCommands.inc"
#include "LiveEncoders.inc"
#include "LiveSubmit.inc"
@implementation XeMTLDevice
#include "LivePipelineAPI.inc"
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

@end
