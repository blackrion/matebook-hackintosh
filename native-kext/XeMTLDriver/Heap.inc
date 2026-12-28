// SPDX-License-Identifier: MIT
// Shared UMA pages. Only the owner of the complete allocation charges the device.
#include <mach/mach_vm.h>
#include <mach/vm_purgable.h>

@interface XeAllocation : NSObject
@property XePrototypeDevice *owner;
@property NSUInteger allocatedSize, heapOffset;
@property id<MTLHeap> heap;
@property (copy) void (^recycle)(void);
@property MTLPurgeableState residency;
@property mach_vm_address_t mapping;
- (void *)allocatePages:(NSUInteger)size;
@end

@implementation XeAllocation
- (instancetype)init {
    if ((self=[super init])) _residency=MTLPurgeableStateNonVolatile;
    return self;
}
- (void *)allocatePages:(NSUInteger)size {
    if (mach_vm_allocate(mach_task_self(),&_mapping,size,VM_FLAGS_ANYWHERE|VM_FLAGS_PURGABLE)!=KERN_SUCCESS)
        return NULL;
    _allocatedSize=size;
    memset((void *)_mapping,0,size); // Populate every page before userptr import.
    return (void *)_mapping;
}
- (id<MTLDevice>)device { return (id)_owner; }
- (void)dealloc {
    if (_mapping) mach_vm_deallocate(mach_task_self(),_mapping,_allocatedSize);
    if (_recycle) _recycle();
    if (!_heap) [_owner releaseBytes:_allocatedSize];
}
- (MTLPurgeableState)setPurgeableState:(MTLPurgeableState)s {
    @synchronized(self) {
        // A suballocation shares a VM object with its neighbours. Never
        // change the object's purgeability on behalf of just one child.
        if (s<MTLPurgeableStateKeepCurrent || s>MTLPurgeableStateEmpty)
            return MTLPurgeableStateKeepCurrent;
        if (_mapping) {
            int state=s==MTLPurgeableStateKeepCurrent ? 0 : (int)s-MTLPurgeableStateNonVolatile;
            vm_purgable_t cmd=s==MTLPurgeableStateKeepCurrent ? VM_PURGABLE_GET_STATE : VM_PURGABLE_SET_STATE;
            if (mach_vm_purgable_control(mach_task_self(),_mapping,cmd,&state)!=KERN_SUCCESS)
                return MTLPurgeableStateKeepCurrent;
            state &= VM_PURGABLE_STATE_MASK;
            if (state==VM_PURGABLE_DENY) return MTLPurgeableStateKeepCurrent;
            return (MTLPurgeableState)(state+MTLPurgeableStateNonVolatile);
        }
        MTLPurgeableState old=_residency;
        if (s==MTLPurgeableStateKeepCurrent) return old;
        if (s==MTLPurgeableStateEmpty || s==MTLPurgeableStateVolatile || s==MTLPurgeableStateNonVolatile)
            _residency=(old==MTLPurgeableStateEmpty && s==MTLPurgeableStateVolatile) ? old : s;
        return old;
    }
}
@end

static MTLSizeAndAlign textureLayout(MTLTextureDescriptor *d) {
    BOOL array=d.textureType==MTLTextureType2DArray && d.arrayLength==4 && d.width==128 &&
        d.usage==(MTLTextureUsageShaderRead|MTLTextureUsageShaderWrite);
    BOOL rt=d.textureType==MTLTextureType2D && d.arrayLength==1 && d.width==256 &&
        d.usage==MTLTextureUsageRenderTarget;
    BOOL volume=d.width==64 && d.arrayLength==1 &&
        ((d.textureType==MTLTextureType3D && d.depth==8) || (d.textureType==MTLTextureTypeCube && d.depth==1)) &&
        d.usage==(MTLTextureUsageShaderRead|MTLTextureUsageShaderWrite);
    BOOL valid=(volume || ((array || rt) && d.depth==1)) && d.pixelFormat==MTLPixelFormatBGRA8Unorm &&
        d.height==d.width && d.sampleCount==1 && d.mipmapLevelCount==1 &&
        d.storageMode==MTLStorageModeShared && d.cpuCacheMode==MTLCPUCacheModeDefaultCache;
    return (MTLSizeAndAlign){valid ? (volume ? 131072u : 262144u) : 0u,4096};
}
