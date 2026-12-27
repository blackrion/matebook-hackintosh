// SPDX-License-Identifier: MIT
- (void)newComputePipelineStateWithFunction:(id<MTLFunction>)fn
                         completionHandler:(MTLNewComputePipelineStateCompletionHandler)handler {
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED,0), ^{
        @autoreleasepool {
            NSError *error=nil;
            id p=[XeMTLDevice xeNewComputePipelineStateWithFunction:fn error:&error];
            handler(p,error);
        }
    });
}
- (void)newRenderPipelineStateWithDescriptor:(MTLRenderPipelineDescriptor *)desc
                          completionHandler:(MTLNewRenderPipelineStateCompletionHandler)handler {
    MTLRenderPipelineDescriptor *snapshot=[desc copy];
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED,0), ^{
        @autoreleasepool {
            NSError *error=nil;
            id p=[XeMTLDevice render:snapshot device:self strict:NO error:&error];
            if (!p && !error) error=[NSError errorWithDomain:MTLLibraryErrorDomain
                code:MTLLibraryErrorCompileFailure userInfo:nil];
            handler(p,error);
        }
    });
}
