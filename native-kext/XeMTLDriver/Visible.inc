// SPDX-License-Identifier: MIT
@interface XeHandle : NSObject
@property XeMTLComputePipelineState *pipeline;
@property XeMTLFunction *function;
@end
@implementation XeHandle
- (NSString *)name { return _function.name; }
- (MTLFunctionType)functionType { return MTLFunctionTypeVisible; }
@end

@interface XeTable : NSObject
@property XeMTLComputePipelineState *pipeline;
@property XeMTLFunction *first, *second;
@end
@implementation XeTable
- (void)setFunction:(id<MTLFunctionHandle>)handle atIndex:(NSUInteger)i {
    XeHandle *h=(id)handle;
    if (i>1 || (h && (![h isMemberOfClass:XeHandle.class] || h.pipeline!=_pipeline)))
        [NSException raise:NSInvalidArgumentException format:@"Invalid visible function slot"];
    @synchronized(self) {
        if (i) self.second=h.function;
        else self.first=h.function;
    }
}
@end
