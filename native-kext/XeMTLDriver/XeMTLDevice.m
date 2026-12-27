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
@end

@implementation XeMTLDevice
- (instancetype)initWithAcceleratorPort:(io_service_t)port {
    uint64_t expected = 0;
    if (!port || IORegistryEntryGetRegistryEntryID(port, &expected) != KERN_SUCCESS)
        return nil;
    self = [super initWithAcceleratorPort:port];
    if (!self || !expected || self.registryID != expected) return nil;
    return self;
}
- (NSString *)name { return @"Intel Xe-LPG (offline skeleton)"; }
- (uint64_t)registryID { return [super registryID]; }
- (id<MTLCommandQueue>)newCommandQueue { return nil; }
- (id<MTLFence>)newFence { return nil; }
@end
