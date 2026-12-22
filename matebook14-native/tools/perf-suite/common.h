#import <Foundation/Foundation.h>
#import <IOSurface/IOSurface.h>
#import <Metal/Metal.h>
#import <QuartzCore/QuartzCore.h>
static void emit(NSDictionary *dict) {
  NSData *data = [NSJSONSerialization dataWithJSONObject:dict
                                                 options:NSJSONWritingSortedKeys
                                                   error:NULL];
  if (!data)
    exit(2);
  fwrite(data.bytes, 1, data.length, stdout);
  puts("");
}
static BOOL flag(NSString *s) {
  return [NSProcessInfo.processInfo.arguments containsObject:s];
}
static id<MTLTexture> surfaceTexture(id<MTLDevice> d, int size) {
  IOSurfaceRef surface = IOSurfaceCreate((__bridge CFDictionaryRef) @{
    (id)kIOSurfaceWidth : @(size),
    (id)kIOSurfaceHeight : @(size),
    (id)kIOSurfaceBytesPerElement : @4,
    (id)kIOSurfacePixelFormat : @((uint32_t)'BGRA')
  });
  if (!surface)
    return nil;
  MTLTextureDescriptor *td = [MTLTextureDescriptor
      texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                   width:size
                                  height:size
                               mipmapped:NO];
  td.storageMode = MTLStorageModeShared;
  td.usage = MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite |
             MTLTextureUsageRenderTarget;
  id<MTLTexture> t = [d newTextureWithDescriptor:td iosurface:surface plane:0];
  CFRelease(surface);
  return t;
}
static BOOL complete(id<MTLCommandBuffer> b) {
  [b commit];
  [b waitUntilCompleted];
  if (b.status != MTLCommandBufferStatusCompleted) {
    NSLog(@"%@", b.error);
    return NO;
  }
  return YES;
}
