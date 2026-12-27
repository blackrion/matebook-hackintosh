// SPDX-License-Identifier: MIT
#import <Metal/Metal.h>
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

@interface XeMTLDevice : MTLIOAccelDevice
+ (instancetype)deviceWithAcceleratorPort:(io_service_t)port;
@end

@implementation XeMTLDevice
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
- (NSString *)name { return @"Intel Xe-LPG (offline skeleton)"; }
- (uint64_t)registryID { return [super registryID]; }
- (id<MTLCommandQueue>)newCommandQueue { return nil; }
- (id<MTLFence>)newFence { return nil; }
@end

// Compile-time method inventories for the inherited private classes.
// Only the Xe classes below publish protocol metadata. The verifier checks
// the actual DSC implementations separately, including missing selectors.
@interface _MTLObjectWithLabel : NSObject @end
@interface _MTLAllocation : _MTLObjectWithLabel @end
@interface _MTLResource : _MTLAllocation @end
@interface MTLIOAccelResource : _MTLResource @end
@interface _MTLCommandQueue : _MTLObjectWithLabel @end
@interface _MTLCommandBuffer : _MTLObjectWithLabel @end

#define XE_METAL_CLASS(base, parent, api) \
    @interface base : parent <api> @end \
    @interface Xe##api : base <api> @end

XE_METAL_CLASS(MTLIOAccelCommandQueue, _MTLCommandQueue, MTLCommandQueue)
XE_METAL_CLASS(MTLIOAccelCommandBuffer, _MTLCommandBuffer, MTLCommandBuffer)
XE_METAL_CLASS(MTLIOAccelBuffer, MTLIOAccelResource, MTLBuffer)
XE_METAL_CLASS(MTLIOAccelTexture, MTLIOAccelResource, MTLTexture)
XE_METAL_CLASS(_MTLLibrary, _MTLObjectWithLabel, MTLLibrary)
XE_METAL_CLASS(_MTLFunction, _MTLObjectWithLabel, MTLFunction)
XE_METAL_CLASS(_MTLComputePipelineState, _MTLAllocation, MTLComputePipelineState)
XE_METAL_CLASS(_MTLRenderPipelineState, _MTLAllocation, MTLRenderPipelineState)
#undef XE_METAL_CLASS

@implementation XeMTLCommandQueue
- (id<MTLCommandBuffer>)commandBuffer { return nil; }
- (id<MTLCommandBuffer>)commandBufferWithUnretainedReferences { return nil; }
- (void)addResidencySets:(const id<MTLResidencySet> __unsafe_unretained *)sets count:(NSUInteger)count {}
- (void)removeResidencySets:(const id<MTLResidencySet> __unsafe_unretained *)sets count:(NSUInteger)count {}
@end

@implementation XeMTLCommandBuffer
- (id<MTLBlitCommandEncoder>)blitCommandEncoder { return nil; }
- (id<MTLComputeCommandEncoder>)computeCommandEncoder { return nil; }
- (id<MTLParallelRenderCommandEncoder>)parallelRenderCommandEncoderWithDescriptor:(MTLRenderPassDescriptor *)desc {
    return nil;
}
- (id<MTLRenderCommandEncoder>)renderCommandEncoderWithDescriptor:(MTLRenderPassDescriptor *)desc { return nil; }
- (id<MTLResourceStateCommandEncoder>)resourceStateCommandEncoder { return nil; }
@end

@implementation XeMTLBuffer
- (id<MTLTexture>)newTextureWithDescriptor:(MTLTextureDescriptor *)desc offset:(NSUInteger)offset
                               bytesPerRow:(NSUInteger)stride { return nil; }
@end

@implementation XeMTLTexture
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

@implementation XeMTLLibrary
- (NSArray<NSString *> *)functionNames { return @[]; }
@end

@implementation XeMTLFunction
- (NSInteger)patchControlPointCount { return 0; }
- (MTLPatchType)patchType { return MTLPatchTypeNone; }
- (NSArray<MTLAttribute *> *)stageInputAttributes { return nil; }
- (NSArray<MTLVertexAttribute *> *)vertexAttributes { return nil; }
@end

@implementation XeMTLComputePipelineState
- (NSUInteger)maxTotalThreadsPerThreadgroup { return 0; }
- (NSUInteger)staticThreadgroupMemoryLength { return 0; }
- (NSUInteger)threadExecutionWidth { return 0; }
@end

@implementation XeMTLRenderPipelineState
- (NSUInteger)maxTotalThreadsPerThreadgroup { return 0; }
@end
