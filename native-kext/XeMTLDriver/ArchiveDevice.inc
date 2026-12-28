// SPDX-License-Identifier: MIT
- (id<MTLBinaryArchive>)newBinaryArchiveWithDescriptor:(MTLBinaryArchiveDescriptor *)desc error:(NSError **)error {
    XeBinaryArchive *archive=desc ? [[XeBinaryArchive alloc] initWithDevice:(id)self url:desc.url] : nil;
    if (!archive) return fail(error,MTLBinaryArchiveDomain,MTLBinaryArchiveErrorInvalidFile,@"Invalid Xe archive");
    return archive;
}
- (id<MTLComputePipelineState>)newComputePipelineStateWithDescriptor:(MTLComputePipelineDescriptor *)desc
    options:(MTLPipelineOption)options reflection:(MTLComputePipelineReflection *__autoreleasing *)reflection error:(NSError **)error {
    if (reflection) *reflection=nil;
    if (options & ~MTLPipelineOptionFailOnBinaryArchiveMiss) return archiveMiss(error);
    NSArray *linked=[desc.linkedFunctions.functions copy];
    if (linked.count) {
        XeMTLFunction *entry=(id)desc.computeFunction;
        if (options || desc.binaryArchives.count || linked.count!=2 ||
            ![entry isMemberOfClass:XeMTLFunction.class] || !argAt(&entry->_air,3,NM_ARG_FUNCTION_TABLE,3) ||
            entry.functionType!=MTLFunctionTypeKernel) return archiveMiss(error);
        for (XeMTLFunction *fn in linked)
            if (![fn isMemberOfClass:XeMTLFunction.class] || fn.functionType!=MTLFunctionTypeVisible)
                return archiveMiss(error);
        XeMTLComputePipelineState *state=linkVisible(entry,linked[0],linked[1]);
        if (!state) return fail(error,MTLLibraryErrorDomain,MTLLibraryErrorCompileFailure,@"Visible link failed");
        state->_entry=entry;
        state->_targets=linked;
        return state;
    }
    NSData *record=lookupArchive(desc.binaryArchives,computeKey((id)desc.computeFunction),self);
    if (record) {
        id state=loadCompute(record,constantABI(&((XeMTLFunction *)desc.computeFunction)->_air));
        return state ?: archiveMiss(error);
    }
    if (options & MTLPipelineOptionFailOnBinaryArchiveMiss) return archiveMiss(error);
    return [XeMTLDevice xeNewComputePipelineStateWithFunction:desc.computeFunction error:error];
}
- (id<MTLRenderPipelineState>)newRenderPipelineStateWithDescriptor:(MTLRenderPipelineDescriptor *)desc
    options:(MTLPipelineOption)options reflection:(MTLRenderPipelineReflection *__autoreleasing *)reflection error:(NSError **)error {
    if (reflection) *reflection=nil;
    if (options & ~MTLPipelineOptionFailOnBinaryArchiveMiss) return archiveMiss(error);
    return [XeMTLDevice render:desc device:self strict:!!(options & MTLPipelineOptionFailOnBinaryArchiveMiss) error:error];
}
