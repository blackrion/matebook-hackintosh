// SPDX-License-Identifier: MIT
#import <objc/runtime.h>
#include <dlfcn.h>
#include <unistd.h>
#include "Segment.h"
#include "LiveSurface.h"
#include "../XeGraphics/core/Cache.h"

// 25G342 x86_64. Apple fills this in the buffer/texture initializers. Do not
// append ICL vendor data or synthesize a GPU address for IOAccelResourceCreate.
typedef struct {
    uint32_t type,flags;
    uint16_t width,height,depth,reserved;
    uint64_t vidBytes,sysBytes;
    uint8_t faces,levels,extra,samples;
    uint32_t options;
    uint64_t opaque,gpuVA,gpuBytes;
    union {
        struct { uint64_t video,system,videoBytes,systemBytes; uint32_t extra; } client;
        struct { uint32_t surface,plane,field,reserved; uint64_t extra[2]; } io;
    } backing;
} XeNewResource;
_Static_assert(sizeof(XeNewResource)==104 && offsetof(XeNewResource,backing)==64,"Family2 NewResource");
// Limits of the complete live path (resource creation through packet encoding).
enum {
    XeMaxThreadsPerGroup=64, XeMaxThreadgroupMemory=32768, XeSampleCount=1,
    XeColorTargets=4, XeTextureSlots=16
};
_Static_assert(XeColorTargets==sizeof(((nm_bindings *)0)->color_attachments)/sizeof(nm_image) &&
               XeTextureSlots==sizeof(((nm_resources *)0)->textures)/sizeof(nm_image),"Metal binding limits");
typedef void (^XeFreeBytes)(void *,NSUInteger);
@interface MTLIOAccelResource (XeAccess)
- (uint32_t)resourceID;
- (void *)resourceRef;
- (void *)virtualAddress;
- (uint64_t)gpuAddress;
@end
@interface MTLIOAccelBuffer (XeCreate)
- (instancetype)initWithDevice:(id)d pointer:(void *)p length:(NSUInteger)n options:(MTLResourceOptions)o
    sysMemSize:(NSUInteger)sys vidMemSize:(NSUInteger)vid args:(XeNewResource *)a argsSize:(unsigned)size deallocator:(XeFreeBytes)freeBytes;
- (instancetype)initWithDevice:(id)d iosurface:(IOSurfaceRef)s args:(XeNewResource *)a argsSize:(unsigned)size;
@end
@interface MTLIOAccelTexture (XeCreate)
- (instancetype)initWithDevice:(id)d descriptor:(MTLTextureDescriptor *)td sysMemSize:(NSUInteger)sys sysMemRowBytes:(NSUInteger)row
    vidMemSize:(NSUInteger)vid vidMemRowBytes:(NSUInteger)stride args:(XeNewResource *)a argsSize:(unsigned)size;
- (instancetype)initWithDevice:(id)d descriptor:(MTLTextureDescriptor *)td iosurface:(IOSurfaceRef)s plane:(unsigned)p
    field:(unsigned)f args:(XeNewResource *)a argsSize:(unsigned)size;
@end
static void xeRequire(BOOL ok) {
    if (!ok) [NSException raise:NSInvalidArgumentException format:@"Invalid or unsupported Xe-LPG Metal command"];
}
static BOOL xeLiveEnabled(void) {
    const char *v=getenv("XE_MTL_LIVE");
    return (v && !strcmp(v,"1")) || access("/Library/Preferences/org.hacktion.xemtl.enable",R_OK)==0;
}
// ICL passes &_res.info, not resourceRef. IOAccelResourceListAddResource
// consumes IOSurface*, packed allocation ID/flags, and the Family2 ID at +16.
typedef struct { void *surface; uint64_t allocation; uint32_t rid; } XeListInfo;
typedef unsigned (*XeListAdd)(void *,const XeListInfo *,unsigned);
static XeListAdd xeListAdd;
static ptrdiff_t xeInfoOffset;
static BOOL xeResolveABI(void) {
    static dispatch_once_t once;
    dispatch_once(&once,^{
        Ivar iv=class_getInstanceVariable(MTLIOAccelResource.class,"_res");
        if (!iv || ivar_getOffset(iv)!=32) return;
        xeInfoOffset=ivar_getOffset(iv)+0x20;
        void *io=dlopen("/System/Library/PrivateFrameworks/IOAccelerator.framework/IOAccelerator",RTLD_LOCAL|RTLD_NOW);
        if (io) xeListAdd=(XeListAdd)dlsym(io,"IOAccelResourceListAddResource");
    });
    return xeListAdd!=NULL;
}
static const XeListInfo *xeInfo(MTLIOAccelResource *r) {
    return (const XeListInfo *)((const char *)(__bridge void *)r+xeInfoOffset);
}
static BOOL xeUsable(MTLIOAccelResource *r) {
    return r && r.resourceRef && r.resourceID && r.gpuAddress && r.gpuAddress<(1ull<<48) &&
        xeResolveABI() && xeInfo(r)->rid==r.resourceID;
}
@interface XeMTLNativeBuffer : MTLIOAccelBuffer <MTLBuffer>
@property(nonatomic,strong) id surfaceOwner;
@end
@implementation XeMTLNativeBuffer
- (void *)contents {
    if (self.storageMode==MTLStorageModePrivate) return NULL;
    return _surfaceOwner ? IOSurfaceGetBaseAddress((__bridge IOSurfaceRef)_surfaceOwner) : [super contents];
}
@end

static unsigned xePixel(MTLPixelFormat f,nm_format *out) {
    switch (f) {
#define XE_PIXEL(fmt,kind,size) case MTLPixelFormat##fmt: *out=kind; return size
    XE_PIXEL(BGRA8Unorm,NM_BGRA8,4);
    XE_PIXEL(BGRA8Unorm_sRGB,NM_BGRA8_SRGB,4);
    XE_PIXEL(RGBA8Unorm,NM_RGBA8,4);
    XE_PIXEL(RGB10A2Unorm,NM_RGB10A2,4);
    XE_PIXEL(RGBA16Float,NM_RGBA16F,8);
    XE_PIXEL(R32Float,NM_R32F,4);
    XE_PIXEL(RG32Float,NM_RG32F,8);
    XE_PIXEL(R8Unorm,NM_R8,1);
    XE_PIXEL(RG8Unorm,NM_RG8,2);
    XE_PIXEL(R16Unorm,NM_R16,2);
    XE_PIXEL(RG16Unorm,NM_RG16,4);
    XE_PIXEL(Depth32Float,NM_R32F,4);
    XE_PIXEL(Stencil8,NM_R8,1);
#undef XE_PIXEL
    default: return 0;
    }
}
static BOOL xeFits(nm_image im,MTLOrigin o,MTLSize s) {
    return !o.z && s.depth==1 && s.width && s.height && o.x<im.width && o.y<im.height &&
        s.width<=im.width-o.x && s.height<=im.height-o.y;
}
@interface XeMTLNativeTexture : MTLIOAccelTexture <MTLTexture>
@property(nonatomic) nm_image image;
@property(nonatomic) unsigned pixelBytes;
@end
@implementation XeMTLNativeTexture
- (void *)xeBytes {
    IOSurfaceRef s=self.iosurface;
    if (!s) return self.virtualAddress;
    return IOSurfaceGetPlaneCount(s) ? IOSurfaceGetBaseAddressOfPlane(s,self.iosurfacePlane):IOSurfaceGetBaseAddress(s);
}
- (void)transfer:(void *)ptr stride:(NSUInteger)stride region:(MTLRegion)r write:(BOOL)write {
    xeRequire(self.storageMode!=MTLStorageModePrivate && ptr && xeFits(_image,r.origin,r.size) &&
        stride>=r.size.width*_pixelBytes && stride<=SIZE_MAX/r.size.height);
    IOSurfaceRef s=self.iosurface;
    IOSurfaceLockOptions flags=write ? 0:kIOSurfaceLockReadOnly;
    if (s) xeRequire(!IOSurfaceLock(s,flags,NULL));
    @try {
        uint8_t *base=self.xeBytes;
        xeRequire(base!=NULL);
        if (!write) { xeFlushLines(base,(unsigned)_image.memory.bytes); xeFlushFence(); }
        for (unsigned row=0;row<r.size.height;row++) {
            unsigned y=(unsigned)r.origin.y+row;
            for (unsigned col=0;col<r.size.width;col++) {
                unsigned x=((unsigned)r.origin.x+col)*_pixelBytes;
                size_t offset=y*_image.pitch+x;
                if (_image.tile4) offset=((y/32)*(_image.pitch/128)+x/128)*4096+
                    ((y%32)/8*2+x%128/64)*512+((y%8)/4*4+x%64/16)*64+y%4*16+x%16;
                uint8_t *user=(uint8_t *)ptr+row*stride+col*_pixelBytes;
                if (write) memcpy(base+offset,user,_pixelBytes); else memcpy(user,base+offset,_pixelBytes);
            }
        }
        if (write) { xeFlushLines(base,(unsigned)_image.memory.bytes); xeFlushFence(); }
    } @finally { if (s) IOSurfaceUnlock(s,flags,NULL); }
}
- (void)getBytes:(void *)p bytesPerRow:(NSUInteger)b fromRegion:(MTLRegion)r mipmapLevel:(NSUInteger)l {
    xeRequire(!l); [self transfer:p stride:b region:r write:NO];
}
- (void)getBytes:(void *)p bytesPerRow:(NSUInteger)b bytesPerImage:(NSUInteger)i fromRegion:(MTLRegion)r mipmapLevel:(NSUInteger)l slice:(NSUInteger)s {
    xeRequire(!s); [self getBytes:p bytesPerRow:b fromRegion:r mipmapLevel:l];
}
- (void)replaceRegion:(MTLRegion)r mipmapLevel:(NSUInteger)l withBytes:(const void *)p bytesPerRow:(NSUInteger)b {
    xeRequire(!l); [self transfer:(void *)p stride:b region:r write:YES];
}
- (void)replaceRegion:(MTLRegion)r mipmapLevel:(NSUInteger)l slice:(NSUInteger)s withBytes:(const void *)p bytesPerRow:(NSUInteger)b bytesPerImage:(NSUInteger)i {
    xeRequire(!s); [self replaceRegion:r mipmapLevel:l withBytes:p bytesPerRow:b];
}
@end
static XeMTLNativeTexture *xeTexture(id dev,MTLTextureDescriptor *d,IOSurfaceRef s,NSUInteger plane) {
    nm_format fmt=NM_BGRA8;
    unsigned bpp=xePixel(d.pixelFormat,&fmt);
    if (!bpp || d.textureType!=MTLTextureType2D || d.mipmapLevelCount!=1 || d.sampleCount!=XeSampleCount ||
        d.depth!=1 || d.arrayLength!=1 || !d.width || !d.height || d.width>16384 || d.height>16384 ||
        d.storageMode==MTLStorageModeMemoryless) return nil;
    BOOL tiled=!s && (d.storageMode==MTLStorageModePrivate || d.pixelFormat==MTLPixelFormatDepth32Float || d.pixelFormat==MTLPixelFormatStencil8);
    NSUInteger row=(d.width*bpp+127)&~127ul;
    NSUInteger offset=0,bytes=(row*((d.height+31)&~31ul)+4095)&~4095ul;
    if (s && IOSurfaceGetPlaneCount(s)) {
        XePlaneLayout view;
        if (!xeVideoPlane(s,d,plane,&view) || view.element!=bpp) return nil;
        row=view.pitch;
        offset=view.offset;
        bytes=row*view.height;
    } else if (s) {
        if (plane || IOSurfaceGetWidth(s)!=d.width || IOSurfaceGetHeight(s)!=d.height ||
            IOSurfaceGetBytesPerElement(s)!=bpp || !IOSurfaceGetBaseAddress(s)) return nil;
        row=IOSurfaceGetBytesPerRow(s);
        bytes=IOSurfaceGetAllocSize(s);
        if (row<d.width*bpp || row>131072 || row%64 || bytes<row*d.height) return nil;
    }
    if (!bytes || bytes>512ul*1024*1024) return nil;
    XeNewResource a={};
    XeMTLNativeTexture *t=s ? [[XeMTLNativeTexture alloc] initWithDevice:dev descriptor:d iosurface:s plane:(unsigned)plane field:0 args:&a argsSize:sizeof(a)] :
        [[XeMTLNativeTexture alloc] initWithDevice:dev descriptor:d sysMemSize:bytes sysMemRowBytes:row vidMemSize:0 vidMemRowBytes:0 args:&a argsSize:sizeof(a)];
    if (!xeUsable(t) || (s && (a.type!=0x82 || t.iosurface!=s || t.iosurfacePlane!=plane)) ||
        (!s && d.storageMode!=MTLStorageModePrivate && !t.virtualAddress) ||
        offset+bytes>(1ull<<48)-t.gpuAddress) return nil;
    t.image=(nm_image){.memory={t.gpuAddress+offset,bytes},.width=(unsigned)d.width,.height=(unsigned)d.height,.pitch=(unsigned)row,.format=fmt,.tile4=tiled};
    t.pixelBytes=bpp;
    return t;
}
