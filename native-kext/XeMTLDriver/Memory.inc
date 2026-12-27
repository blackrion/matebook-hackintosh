// SPDX-License-Identifier: MIT
- (NSUInteger)currentAllocatedSize { @synchronized(self) { return _resident; } }
- (void)releaseBytes:(NSUInteger)n { @synchronized(self) { _resident-=n; } }
- (void)charge:(XeAllocation *)r size:(NSUInteger)n {
    r.owner=self;
    r.allocatedSize=n;
    @synchronized(self) { _resident+=n; }
}
- (MTLSizeAndAlign)heapBufferSizeAndAlignWithLength:(NSUInteger)n options:(MTLResourceOptions)o {
    return (MTLSizeAndAlign){o || n>(1u<<24) ? 0 : (n+4095)&~4095ull,4096};
}
- (MTLSizeAndAlign)heapTextureSizeAndAlignWithDescriptor:(MTLTextureDescriptor *)d {
    return textureLayout(d);
}
- (id<MTLHeap>)newHeapWithDescriptor:(MTLHeapDescriptor *)d {
    if (d.hazardTrackingMode==MTLHazardTrackingModeTracked || d.type!=MTLHeapTypeAutomatic || d.storageMode!=MTLStorageModeShared ||
        d.cpuCacheMode!=MTLCPUCacheModeDefaultCache || !d.size || d.size>(1u<<28)) return nil;
    NSUInteger n=(d.size+4095)&~4095ull;
    XeHeap *h=[XeHeap new];
    h.base=[h allocatePages:n];
    if (!h.base) return nil;
    h.used=[NSMutableIndexSet new];
    [self charge:h size:n];
    return (id)h;
}
