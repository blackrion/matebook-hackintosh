// SPDX-License-Identifier: MIT
@interface MTLIOAccelCommandBuffer (XeComplete)
- (void)didCompleteWithStartTime:(uint64_t)start endTime:(uint64_t)end error:(NSError *)error;
@end
static void xeSync(NSSet *resources) {
    for (MTLIOAccelResource *r in resources) {
        if ([r isKindOfClass:XeMTLNativeBuffer.class]) {
            XeMTLNativeBuffer *b=(id)r;
            if (b.contents) xeFlushLines(b.contents,(unsigned)b.length);
        } else {
            XeMTLNativeTexture *t=(id)r;
            if (t.xeBytes) xeFlushLines(t.xeBytes,(unsigned)t.image.memory.bytes);
        }
    }
    xeFlushFence();
}
// The shadow list preserves references across all segments. Family2 owns
// the actual shmem, block cookies, scheduling and completion notifications.
@implementation XeMTLNativeCommandBuffer {
    NSMutableSet *_held,*_written;
    XeMTLNativeBuffer *_previous;
    unsigned _engine;
}
- (XeMTLNativeBuffer *)dependencyForEngine:(unsigned)engine { return _engine!=engine ? _previous:nil; }
- (XeLivePass *)xePass {
    XeLivePass *pass=[XeLivePass new];
    pass.cb=self;
    return pass;
}
- (id<MTLBlitCommandEncoder>)blitCommandEncoder {
    XeMTLNativeBlitEncoder *e=[[XeMTLNativeBlitEncoder alloc] initWithCommandBuffer:self];
    e.pass=self.xePass;
    return e;
}
- (id<MTLComputeCommandEncoder>)computeCommandEncoder {
    XeMTLNativeComputeEncoder *e=[[XeMTLNativeComputeEncoder alloc] initWithCommandBuffer:self];
    e.pass=self.xePass;
    return e;
}
- (id<MTLRenderCommandEncoder>)renderCommandEncoderWithDescriptor:(MTLRenderPassDescriptor *)d {
    XeMTLNativeRenderEncoder *e=[[XeMTLNativeRenderEncoder alloc] initWithCommandBuffer:self descriptor:d];
    e.pass=self.xePass;
    [e attachments:d];
    return e;
}
- (void)submitArena:(XeMTLNativeBuffer *)arena exec:(XeBatchExec)cmd reads:(NSArray *)reads writes:(NSArray *)writes {
    if (!_held) { _held=[NSMutableSet set]; _written=[NSMutableSet set]; }
    NSMutableOrderedSet *list=[NSMutableOrderedSet orderedSetWithObject:arena];
    [list addObjectsFromArray:reads]; [list addObjectsFromArray:writes];
    for (MTLIOAccelResource *r in list) {
        xeRequire(([r isKindOfClass:XeMTLNativeTexture.class] || [r isKindOfClass:XeMTLNativeBuffer.class]) &&
            [(id<MTLResource>)r device]==self.device && xeUsable(r));
    }
    xeRequire(xeBatchRange(&cmd,arena.gpuAddress,arena.length));
    void *ptr=NULL,*end=NULL;
    [self getCurrentKernelCommandBufferPointer:&ptr end:&end];
    if (!ptr || (uintptr_t)end<(uintptr_t)ptr+sizeof(cmd)) {
        [self growKernelCommandBuffer:sizeof(cmd)];
        [self getCurrentKernelCommandBufferPointer:&ptr end:&end];
    }
    xeRequire(ptr && (uintptr_t)end>=(uintptr_t)ptr+sizeof(cmd));
    [self beginSegment:ptr];
    void *resources=self.ioAccelResourceList;
    xeRequire(resources!=NULL);
    for (MTLIOAccelResource *r in list) {
        BOOL write=r==arena || [writes containsObject:r];
        // ICL's tracked usage masks have bit 0 set for writes, clear for reads.
        xeRequire(xeListAdd(resources,xeInfo(r),write ? 1:0)!=UINT32_MAX);
        [_held addObject:r];
        if (write) [_written addObject:r];
    }
    memcpy(ptr,&cmd,sizeof(cmd));
    [self setCurrentKernelCommandBufferPointer:(uint8_t *)ptr+sizeof(cmd)];
    [self endCurrentSegment];
    _previous=arena;
    _engine=cmd.engine;
}
- (void)commit { xeSync(_held); [super commit]; }
- (void)didCompleteWithStartTime:(uint64_t)start endTime:(uint64_t)end error:(NSError *)error {
    xeSync(_written);
    [super didCompleteWithStartTime:start endTime:end error:error];
    _previous=nil; _written=nil; _held=nil;
}
@end
