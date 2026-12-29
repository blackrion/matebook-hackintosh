// SPDX-License-Identifier: MIT
// Tahoe 25G342 x86_64 compile-time private Metal/MPS protocol & base declarations.
// Uniquified by libobjc against dyld_shared_cache_x86_64h at bundle load time
// and verified automatically against AppleIntelICLGraphicsMTLDriver in metal_resources.m.
#pragma once
#import <Metal/Metal.h>

@protocol MPSPlugin
@end

@protocol MTLDeviceSPI <MTLDevice>
@end

@protocol MTLCommandQueueSPI <MTLCommandQueue>
@end

@protocol MTLCommandBufferSPI <MTLCommandBuffer>
@end

@protocol MTLResourceSPI <MTLResource>
@end

@protocol MTLBufferSPI <MTLBuffer, MTLResourceSPI>
@end

@protocol MTLTextureSPI <MTLTexture, MTLResourceSPI>
@end

@protocol MTLTextureImplementation
- (NSString *)formattedDescription:(NSUInteger)indent;
@end

@protocol MTLCommandEncoderSPI <MTLCommandEncoder>
@end

@protocol MTLComputeCommandEncoderSPI <MTLComputeCommandEncoder, MTLCommandEncoderSPI>
@end

@protocol MTLRenderCommandEncoderSPI <MTLRenderCommandEncoder, MTLCommandEncoderSPI>
@end

@protocol MTLPipelineStateWithProgramAddressTable
@end

@protocol MTLComputePipelineStateSPI <MTLComputePipelineState, MTLPipelineStateWithProgramAddressTable>
@end

@protocol MTLRenderPipelineStateSPI <MTLRenderPipelineState, MTLPipelineStateWithProgramAddressTable>
@end

@protocol MTLDepthStencilStateSPI <MTLDepthStencilState>
@end

@protocol MTLSamplerStateSPI <MTLSamplerState>
@end

@interface _MTLDepthStencilState : NSObject <MTLDepthStencilState, MTLDepthStencilStateSPI>
- (instancetype)initWithDevice:(id<MTLDevice>)device depthStencilDescriptor:(MTLDepthStencilDescriptor *)descriptor;
@end

@interface _MTLSamplerState : NSObject <MTLSamplerState, MTLSamplerStateSPI>
- (instancetype)initWithDevice:(id<MTLDevice>)device samplerDescriptor:(MTLSamplerDescriptor *)descriptor;
@end
