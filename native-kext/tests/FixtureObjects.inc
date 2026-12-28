// SPDX-License-Identifier: MIT
static id<MTLLibrary> library(id<MTLDevice> d, NSString *name) {
    NSData *data = [NSData dataWithContentsOfFile:name.isAbsolutePath?name:[NSString stringWithFormat:@"build/%@.metallib", name]];
    if (!data.length) return nil;
    dispatch_data_t blob = dispatch_data_create(data.bytes, data.length, NULL, DISPATCH_DATA_DESTRUCTOR_DEFAULT);
    return [d newLibraryWithData:blob error:NULL];
}

static id<MTLTexture> surfaceTarget(id<MTLDevice> d, MTLTextureUsage usage) {
    NSDictionary *props = @{
        (id)kIOSurfaceWidth : @256,
        (id)kIOSurfaceHeight : @256,
        (id)kIOSurfaceBytesPerElement : @4,
        (id)kIOSurfaceBytesPerRow : @1024,
        (id)kIOSurfacePixelFormat : @0x42475241
    };
    id owner = CFBridgingRelease(IOSurfaceCreate((__bridge CFDictionaryRef)props));
    IOSurfaceRef s = (__bridge IOSurfaceRef)owner;
    if (!s || IOSurfaceLock(s, 0, NULL)) return nil;
    uint32_t *pixels = IOSurfaceGetBaseAddress(s);
    for (unsigned i = 0; i < 65536; i++)
        pixels[i] = 0xdeadbeef;
    if (IOSurfaceUnlock(s, 0, NULL)) return nil;
    MTLTextureDescriptor *desc =
        [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                                           width:256
                                                          height:256
                                                       mipmapped:NO];
    desc.storageMode = MTLStorageModeShared;
    desc.usage = usage;
    return [d newTextureWithDescriptor:desc iosurface:s plane:0];
}

// Tile4 is stored as opaque 128-byte x 32-row tiles in the IOSurface.
static unsigned tileIndex(unsigned x, unsigned y) {
    unsigned tile = (y / 32) * 8 + x / 32;
    unsigned block = (y % 32 / 8) * 2 + x % 32 / 16;
    unsigned line = (y % 8 / 4) * 4 + x % 16 / 4;
    return tile * 1024 + block * 128 + line * 16 + (y % 4) * 4 + x % 4;
}
