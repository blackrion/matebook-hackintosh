// SPDX-License-Identifier: MIT
// This transport imports whole pages. A linear buffer is a rectangle
// of 1024-byte rows. Reject partial rows and aliases before creating a VM.
@interface XeMTLBlitCommandEncoder : XeEncoder
@end
@implementation XeMTLBlitCommandEncoder
- (void)copyFromBuffer:(id<MTLBuffer>)src toBuffer:(id<MTLBuffer>)dst {
    if (![src isMemberOfClass:XeMTLBuffer.class]) { self.cb.invalid = YES; return; }
    [self copyFromBuffer:src sourceOffset:0 toBuffer:dst destinationOffset:0 size:src.length];
}
- (void)copyFromBuffer:(id<MTLBuffer>)src sourceOffset:(NSUInteger)x
              toBuffer:(id<MTLBuffer>)dst destinationOffset:(NSUInteger)y size:(NSUInteger)n {
    if (![self canEncode] || ![src isMemberOfClass:XeMTLBuffer.class] ||
        ![dst isMemberOfClass:XeMTLBuffer.class] || src == dst || !n || n%1024 || n>262144 ||
        x%4096 || y%4096 || x>src.length || n>src.length-x || y>dst.length || n>dst.length-y) {
        self.cb.invalid = YES;
        return;
    }
    self.cb.operation = ^BOOL(const XeTransport *t) {
        size_t length = (n+4095)&~4095ull;
        uintptr_t a=(uintptr_t)src.contents+x, b=(uintptr_t)dst.contents+y;
        if ((a>b ? a-b : b-a)<length) return NO;
        return t->blit && t->blit((XeBinding){(void *)a,length,0},(XeBinding){(void *)b,length,0},
                                  (unsigned)n/1024,false,false);
    };
}
- (void)copyFromTexture:(id<MTLTexture>)src sourceSlice:(NSUInteger)s sourceLevel:(NSUInteger)l
           sourceOrigin:(MTLOrigin)a sourceSize:(MTLSize)n toTexture:(id<MTLTexture>)dst
       destinationSlice:(NSUInteger)d destinationLevel:(NSUInteger)m destinationOrigin:(MTLOrigin)b {
    if (![self canEncode] || ![src isMemberOfClass:XeMTLTexture.class] ||
        ![dst isMemberOfClass:XeMTLTexture.class] || src.pixelFormat != MTLPixelFormatBGRA8Unorm ||
        dst.pixelFormat != src.pixelFormat || !src.iosurface || !dst.iosurface ||
        IOSurfaceGetID(src.iosurface)==IOSurfaceGetID(dst.iosurface) || s || l || d || m ||
        a.x || a.y || a.z || b.x || b.y || b.z || n.width!=256 || n.height!=256 || n.depth!=1) {
        self.cb.invalid = YES;
        return;
    }
    self.cb.operation = ^BOOL(const XeTransport *t) {
        return t->blit && t->blit((XeBinding){IOSurfaceGetBaseAddress(src.iosurface),262144,0},
                                  (XeBinding){IOSurfaceGetBaseAddress(dst.iosurface),262144,0},256,
                                  !IOSurfaceGetPixelFormat(src.iosurface),!IOSurfaceGetPixelFormat(dst.iosurface));
    };
}
@end
