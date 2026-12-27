// SPDX-License-Identifier: MIT
@interface XeHeap : XeAllocation
@property (atomic,copy) NSString *label;
@property void *base;
@property NSMutableIndexSet *used;
@end
@implementation XeHeap
- (MTLHeapType)type { return MTLHeapTypeAutomatic; }
- (NSUInteger)currentAllocatedSize { return self.allocatedSize; }
- (MTLCPUCacheMode)cpuCacheMode { return MTLCPUCacheModeDefaultCache; }
- (MTLHazardTrackingMode)hazardTrackingMode { return MTLHazardTrackingModeUntracked; }
- (MTLResourceOptions)resourceOptions { return MTLResourceStorageModeShared|MTLResourceHazardTrackingModeUntracked; }
- (NSUInteger)size { return self.allocatedSize; }
- (MTLStorageMode)storageMode { return MTLStorageModeShared; }
- (NSUInteger)usedSize { @synchronized(self) { return _used.count*4096; } }

// Search only page-aligned starts. Mark the run while still holding the lock.
- (NSRange)find:(NSUInteger)bytes alignment:(NSUInteger)a {
    NSRange best={0,0};
    if (!a || (a & (a-1)) || a>self.size) return best;
    for (NSUInteger start=0;start<self.size;) {
        start=(start+a-1)&~(a-1);
        if (start>=self.size) break;
        NSUInteger next=[_used indexGreaterThanOrEqualToIndex:start/4096];
        NSUInteger end=next==NSNotFound ? self.size : next*4096;
        if (bytes && end-start>=bytes) return NSMakeRange(start,bytes);
        if (end-start>best.length) best=NSMakeRange(start,end-start);
        start=end+4096;
    }
    return best;
}
- (NSUInteger)maxAvailableSizeWithAlignment:(NSUInteger)a {
    if (a && (a & (a-1))) return 0;
    @synchronized(self) { return [self find:0 alignment:MAX(a,4096u)].length; }
}
- (void *)reserve:(NSUInteger)n resource:(XeAllocation *)r {
    if (!n || !r) return NULL;
    @synchronized(self) {
        NSRange run=[self find:n alignment:4096];
        if (run.length!=n) return NULL;
        NSRange pages=NSMakeRange(run.location/4096,n/4096);
        [_used addIndexesInRange:pages];
        r.heap=(id)self;
        r.owner=self.owner;
        r.heapOffset=run.location;
        r.allocatedSize=n;
        r.recycle=^{ @synchronized(self) { [self->_used removeIndexesInRange:pages]; } };
        return (uint8_t *)_base+run.location;
    }
}
- (id<MTLBuffer>)newBufferWithLength:(NSUInteger)n options:(MTLResourceOptions)o {
    if (o || !n || n>(1u<<24)) return nil;
    XeMTLBuffer *b=[XeMTLBuffer new];
    b.requested=n;
    b.capacity=(n+4095)&~4095ull;
    b.pages=[self reserve:b.capacity resource:b];
    return b.pages ? (id)b : nil;
}
- (id<MTLTexture>)newTextureWithDescriptor:(MTLTextureDescriptor *)d {
    XeMTLTexture *t=[XeMTLTexture new];
    t.linear=[self reserve:textureLayout(d).size resource:t];
    if (!t.linear) return nil;
    t.side=d.width; t.layers=d.textureType==MTLTextureTypeCube ? 6 : d.depth==8 ? 8 : 0;
    t.usage=d.usage;
    t.format=d.pixelFormat;
    return (id)t;
}
@end
