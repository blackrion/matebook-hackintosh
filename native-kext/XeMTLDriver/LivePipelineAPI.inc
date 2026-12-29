// SPDX-License-Identifier: MIT
// Keep every public PSO factory on the same owner and the same encoder ABI.
// Prototype archive records have neither relocations nor live resource state.
static id xeBuildPipeline(id<MTLDevice> dev, id<MTLFunction> fn, MTLComputePipelineDescriptor *compute,
                          MTLRenderPipelineDescriptor *render, MTLPipelineOption options, NSError **error) {
    if (options & MTLPipelineOptionFailOnBinaryArchiveMiss)
        return fail(error,MTLBinaryArchiveDomain,MTLBinaryArchiveErrorCompilationFailure,@"No relocatable Xe pipeline in archive");
    // Metal materializes an empty stageInputDescriptor even for a plain kernel.
    MTLStageInputOutputDescriptor *input=compute.stageInputDescriptor;
    for (unsigned i=0;input && i<31;i++) {
        if (input.attributes[i].format!=MTLAttributeFormatInvalid)
            return fail(error,MTLLibraryErrorDomain,MTLLibraryErrorUnsupported,@"Xe stage inputs are unavailable");
    }
    if (options || compute.linkedFunctions.functions.count || render.vertexLinkedFunctions.functions.count ||
        render.fragmentLinkedFunctions.functions.count ||
        compute.threadGroupSizeIsMultipleOfThreadExecutionWidth || compute.maxTotalThreadsPerThreadgroup)
        return fail(error,MTLLibraryErrorDomain,MTLLibraryErrorUnsupported,@"Unsupported Xe pipeline options");
    id<MTLFunction> first=render ? render.vertexFunction : compute ? compute.computeFunction : fn;
    if (![first isKindOfClass:XeMTLFunction.class] || first.device!=dev ||
        first.functionType!=(render ? MTLFunctionTypeVertex:MTLFunctionTypeKernel) ||
        (render && (![render.fragmentFunction isKindOfClass:XeMTLFunction.class] ||
                    render.fragmentFunction.device!=dev || render.fragmentFunction.functionType!=MTLFunctionTypeFragment)))
        return fail(error,MTLLibraryErrorDomain,MTLLibraryErrorCompileFailure,@"Invalid Xe function stage or device");
    NSError *reason=nil;
    id state=xeLivePipeline(dev,render ? nil:first,render,&reason);
    if (!state && error) *error=reason ?: [NSError errorWithDomain:MTLLibraryErrorDomain code:MTLLibraryErrorUnsupported
        userInfo:@{NSLocalizedDescriptionKey:@"Unsupported Xe pipeline descriptor"}];
    return state;
}
- (id<MTLBinaryArchive>)newBinaryArchiveWithDescriptor:(MTLBinaryArchiveDescriptor *)d error:(NSError **)error {
    return fail(error,MTLBinaryArchiveDomain,MTLBinaryArchiveErrorUnexpectedElement,@"Live Xe pipeline archives are unavailable");
}
- (id<MTLComputePipelineState>)newComputePipelineStateWithFunction:(id<MTLFunction>)fn options:(MTLPipelineOption)o
    reflection:(MTLComputePipelineReflection *__autoreleasing *)r error:(NSError **)e {
    if (r) *r=nil;
    return xeBuildPipeline((id)self,fn,nil,nil,o,e);
}
- (id<MTLComputePipelineState>)newComputePipelineStateWithDescriptor:(MTLComputePipelineDescriptor *)d options:(MTLPipelineOption)o
    reflection:(MTLComputePipelineReflection *__autoreleasing *)r error:(NSError **)e {
    if (r) *r=nil;
    return xeBuildPipeline((id)self,nil,d,nil,o,e);
}
- (id<MTLRenderPipelineState>)newRenderPipelineStateWithDescriptor:(MTLRenderPipelineDescriptor *)d options:(MTLPipelineOption)o
    reflection:(MTLRenderPipelineReflection *__autoreleasing *)r error:(NSError **)e {
    if (r) *r=nil;
    return xeBuildPipeline((id)self,nil,nil,d,o,e);
}
static void xePipelineAsync(id<MTLDevice> dev, id<MTLFunction> fn, MTLComputePipelineDescriptor *compute,
                            MTLRenderPipelineDescriptor *render, MTLPipelineOption options,
                            void (^complete)(id,NSError *)) {
    MTLComputePipelineDescriptor *cs=[compute copy];
    MTLRenderPipelineDescriptor *rs=[render copy];
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED,0), ^{
        @autoreleasepool {
            NSError *error=nil;
            id p=xeBuildPipeline(dev,fn,cs,rs,options,&error);
            complete(p,error);
        }
    });
}
- (void)newComputePipelineStateWithFunction:(id<MTLFunction>)fn completionHandler:(MTLNewComputePipelineStateCompletionHandler)handler {
    xePipelineAsync((id)self,fn,nil,nil,0,handler);
}
- (void)newRenderPipelineStateWithDescriptor:(MTLRenderPipelineDescriptor *)d completionHandler:(MTLNewRenderPipelineStateCompletionHandler)handler {
    xePipelineAsync((id)self,nil,nil,d,0,handler);
}
- (void)newComputePipelineStateWithFunction:(id<MTLFunction>)fn options:(MTLPipelineOption)o
    completionHandler:(MTLNewComputePipelineStateWithReflectionCompletionHandler)handler {
    xePipelineAsync((id)self,fn,nil,nil,o,^(id p,NSError *e){ handler(p,nil,e); });
}
- (void)newComputePipelineStateWithDescriptor:(MTLComputePipelineDescriptor *)d options:(MTLPipelineOption)o
    completionHandler:(MTLNewComputePipelineStateWithReflectionCompletionHandler)handler {
    xePipelineAsync((id)self,nil,d,nil,o,^(id p,NSError *e){ handler(p,nil,e); });
}
- (void)newRenderPipelineStateWithDescriptor:(MTLRenderPipelineDescriptor *)d options:(MTLPipelineOption)o
    completionHandler:(MTLNewRenderPipelineStateWithReflectionCompletionHandler)handler {
    xePipelineAsync((id)self,nil,nil,d,o,^(id p,NSError *e){ handler(p,nil,e); });
}
