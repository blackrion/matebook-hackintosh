// SPDX-License-Identifier: MIT
#import <Metal/Metal.h>

// Class entry points share the device implementation without opening a port.
@protocol XeCompiler
+ (id<MTLLibrary>)xeNewLibraryWithData:(dispatch_data_t)data error:(NSError **)error;
@end
