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
    NSData *record=lookupArchive(desc.binaryArchives,computeKey((id)desc.computeFunction),self);
    if (record) {
        id state=loadCompute(record,[desc.computeFunction.name isEqual:@"specialize"]);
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
