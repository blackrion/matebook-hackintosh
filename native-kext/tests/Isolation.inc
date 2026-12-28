// SPDX-License-Identifier: MIT
@protocol XeQueueControl
- (void)xeRevoke;
- (void)xeCancel;
@end

static int isolationTest(id<MTLDevice> d) {
    id<MTLBuffer> a=[d newBufferWithLength:4096 options:0], b=[d newBufferWithLength:4096 options:0];
    MTLTextureDescriptor *desc=[MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
        width:256 height:256 mipmapped:NO];
    desc.storageMode=MTLStorageModeShared;
    desc.usage=MTLTextureUsageRenderTarget;
    id<MTLTexture> t=[d newTextureWithDescriptor:desc];
    CHECK(a && b && t);
    for (id<MTLResource> r in @[a,t]) {
        CHECK([r setPurgeableState:MTLPurgeableStateVolatile]==MTLPurgeableStateNonVolatile);
        CHECK([r setPurgeableState:MTLPurgeableStateKeepCurrent]==MTLPurgeableStateVolatile);
        CHECK([r setPurgeableState:MTLPurgeableStateEmpty]==MTLPurgeableStateVolatile);
        CHECK([r setPurgeableState:MTLPurgeableStateNonVolatile]==MTLPurgeableStateEmpty);
        CHECK([r setPurgeableState:MTLPurgeableStateKeepCurrent]==MTLPurgeableStateNonVolatile);
    }
    const NSInteger codes[]={MTLCommandBufferErrorAccessRevoked,MTLCommandBufferErrorNotPermitted,
        MTLCommandBufferErrorInvalidResource,MTLCommandBufferErrorTimeout};
    for (unsigned i=0;i<4;i++) {
        id<MTLCommandQueue> q=[d newCommandQueue];
        id<MTLCommandBuffer> cb=[q commandBuffer];
        id<MTLSharedEvent> event=[d newSharedEvent];
        if (i==3) [cb encodeWaitForEvent:event value:1];
        id<MTLBlitCommandEncoder> e=[cb blitCommandEncoder];
        CHECK(e);
        [e copyFromBuffer:a sourceOffset:0 toBuffer:b destinationOffset:0 size:4096];
        if (i==2) CHECK(![cb computeCommandEncoder]);
        [e endEncoding];
        [cb encodeSignalEvent:event value:2];
        if (!i) [(id<XeQueueControl>)q xeRevoke];
        if (i==1) [(id<XeQueueControl>)cb xeCancel];
        __block NSError *error=nil;
        [cb addCompletedHandler:^(id<MTLCommandBuffer> done){ error=done.error; }];
        CHECK(!rejected(cb) && error==cb.error && error.code==codes[i] && !event.signaledValue);
        CHECK(![cb blitCommandEncoder] && cb.error==error);
    }
    puts("Isolation: revoke, cancel, overlapping encoder, timeout, purgeable transitions passed");
    return 0;
}
