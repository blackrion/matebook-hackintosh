// SPDX-License-Identifier: MIT
#import <Metal/Metal.h>

// Class entry points share the device implementation without opening a port.
@protocol XeCompiler
+ (id<MTLLibrary>)xeNewLibraryWithData:(dispatch_data_t)data error:(NSError **)error;
+ (id<MTLComputePipelineState>)xeNewComputePipelineStateWithFunction:(id<MTLFunction>)fn error:(NSError **)error;
+ (id<MTLRenderPipelineState>)xeNewRenderPipelineStateWithDescriptor:(MTLRenderPipelineDescriptor *)desc error:(NSError **)error;
@end

@protocol XeISA
- (NSData *)xeCode:(MTLFunctionType)stage;
- (NSUInteger)xeWidth:(MTLFunctionType)stage;
- (NSData *)xeHash:(MTLFunctionType)stage;
@end

@protocol XeDeviceFactory
+ (id<MTLDevice>)xeDeviceWithLiveTransport:(BOOL)live;
@end
