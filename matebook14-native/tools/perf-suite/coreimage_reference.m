// Exercise the same Core Image graph through the system software renderer,
// a Metal-backed bitmap and a caller-supplied Metal command buffer.
#import "common.h"
#import <CoreImage/CoreImage.h>

enum { W = 769, H = 511 }; // Odd dimensions also exercise partial thread groups.

static NSData *pattern(BOOL overlay) {
  NSMutableData *data = [NSMutableData dataWithLength:W * H * 4];
  uint8_t *dst = data.mutableBytes;
  for (unsigned y = 0; y < H; ++y)
    for (unsigned x = 0; x < W; ++x) {
      unsigned a = overlay ? (x * 3 + y * 7) % 256 : 255;
      *dst++ = ((overlay ? y : x) % 256) * a / 255;
      *dst++ = ((overlay ? x : 3 * y) % 256) * a / 255;
      *dst++ = (((x / 17) ^ (y / 23)) & 1) ? a : 0;
      *dst++ = a;
    }
  return data;
}

static NSDictionary *compareImage(NSString *name, CIImage *im, CGRect region,
                                  id<MTLCommandQueue> queue, CIContext *gpu, CIContext *cpu,
                                  CGColorSpaceRef output, NSData *original) {
  size_t w = region.size.width, h = region.size.height, bytes = w * h * 4;
  NSMutableData *reference = [NSMutableData dataWithLength:bytes];
  NSMutableData *bitmap = [NSMutableData dataWithLength:bytes];
  NSMutableData *texture = [NSMutableData dataWithLength:bytes];
  MTLTextureDescriptor *desc = [MTLTextureDescriptor
      texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm width:w height:h mipmapped:NO];
  desc.storageMode = MTLStorageModeShared;
  desc.usage = MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite | MTLTextureUsageRenderTarget;
  id<MTLTexture> result = [queue.device newTextureWithDescriptor:desc];
  id<MTLCommandBuffer> cb = [queue commandBuffer];
  if (!result || !cb || !im)
    return @{@"case": name, @"error": @"creation"};
  memset(reference.mutableBytes, 0x6D, bytes);
  [cpu render:im toBitmap:reference.mutableBytes rowBytes:w*4 bounds:region
        format:kCIFormatRGBA8 colorSpace:output];
  [gpu render:im toBitmap:bitmap.mutableBytes rowBytes:w*4 bounds:region
        format:kCIFormatRGBA8 colorSpace:output];
  [gpu render:im toMTLTexture:result commandBuffer:cb bounds:region colorSpace:output];
  if (!complete(cb))
    return @{@"case": name, @"error": cb.error.localizedDescription ?: @"command buffer"};
  [result getBytes:texture.mutableBytes bytesPerRow:w*4 fromRegion:MTLRegionMake2D(0,0,w,h)
        mipmapLevel:0];
  const uint8_t *ref = reference.bytes, *render = bitmap.bytes, *tex = texture.bytes;
  size_t peak = 0, sum = 0, nonopaque = 0, histogram[256] = {};
  for (size_t y = 0; y < h; ++y)
    for (size_t x = 0; x < w*4; ++x) {
      // The bitmap starts at the upper left. The Metal destination's first
      // row is at y=0 in CI coordinates. The identity test pins this mapping.
      size_t i = y*w*4 + x, j = (h-1-y)*w*4 + x;
      size_t d = MAX(abs(ref[i] - render[i]), abs(ref[i] - tex[j]));
      peak = MAX(peak, d);
      sum += d;
      histogram[d]++;
      if (x % 4 == 3)
        nonopaque += ref[i] != 255 || render[i] != 255 || tex[j] != 255;
    }
  size_t tail = bytes, p999 = 0;
  while (p999 < 255 && (tail -= histogram[p999]) > bytes/1000)
    ++p999;
  BOOL identity = [name isEqual:@"identity"];
  BOOL expected = [reference isEqualToData:original] == identity;
  // Local 8-bit regression bounds, not a display calibration or an Apple spec.
  BOOL ok = expected && nonopaque == 0 && peak <= (identity ? 0 : 4) && p999 <= 2;
  return @{@"case": name, @"channels": @(bytes), @"max": @(peak), @"mean": @((double)sum/bytes),
           @"p999": @(p999), @"nonopaque": @(nonopaque), @"reference_ok": @(expected),
           @"gpu_ms": @((cb.GPUEndTime - cb.GPUStartTime)*1000.), @"passed": @(ok)};
}

int main(void) {
  @autoreleasepool {
    id<MTLCommandQueue> queue = [MTLCreateSystemDefaultDevice() newCommandQueue];
    CGColorSpaceRef srgb = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    CGColorSpaceRef p3 = CGColorSpaceCreateWithName(kCGColorSpaceDisplayP3);
    CGColorSpaceRef working = CGColorSpaceCreateWithName(kCGColorSpaceExtendedLinearSRGB);
    if (!queue || !working || !srgb || !p3)
      return 2;
    NSDictionary *options = @{kCIContextWorkingColorSpace: (__bridge id)working,
                              kCIContextWorkingFormat: @(kCIFormatRGBAh), kCIContextCacheIntermediates: @NO};
    NSMutableDictionary *software = [options mutableCopy];
    software[kCIContextUseSoftwareRenderer] = @YES;
    CIContext *cpu = [CIContext contextWithOptions:software];
    CIContext *gpu = [CIContext contextWithMTLCommandQueue:queue options:options];
    if (!cpu || !gpu)
      return 2;
    NSData *source = pattern(NO);
    CIImage *base = [CIImage imageWithBitmapData:source bytesPerRow:W*4 size:CGSizeMake(W,H)
                                          format:kCIFormatRGBA8 colorSpace:srgb];
    CIImage *layer = [CIImage imageWithBitmapData:pattern(YES) bytesPerRow:W*4 size:CGSizeMake(W,H)
                                           format:kCIFormatRGBA8 colorSpace:p3];
    NSMutableArray *rows = [NSMutableArray array];
    BOOL valid = YES;
    for (NSString *name in @[@"identity", @"source-over-P3", @"blur", @"adjust",
                             @"sepia", @"tone-curve", @"lanczos"]) {
      @autoreleasepool {
        CIImage *im = base;
        CGRect region = base.extent;
        if ([name isEqual:@"source-over-P3"])
          im = [layer imageByCompositingOverImage:base];
        else if ([name isEqual:@"blur"])
          im = [[[base imageByClampingToExtent] imageByApplyingGaussianBlurWithSigma:7]
                    imageByCroppingToRect:region];
        else if ([name isEqual:@"adjust"])
          im = [base imageByApplyingFilter:@"CIColorControls" withInputParameters:
                @{kCIInputContrastKey:@1.12, kCIInputBrightnessKey:@.07, kCIInputSaturationKey:@.8}];
        else if ([name isEqual:@"sepia"])
          im = [base imageByApplyingFilter:@"CISepiaTone" withInputParameters:@{kCIInputIntensityKey:@.63}];
        else if ([name isEqual:@"tone-curve"])
          im = [base imageByApplyingFilter:@"CIToneCurve" withInputParameters:
                @{@"inputPoint2":[CIVector vectorWithX:.5 Y:.75]}];
        else if ([name isEqual:@"lanczos"]) {
          im = [[base imageByClampingToExtent] imageByApplyingFilter:@"CILanczosScaleTransform"
                withInputParameters:@{kCIInputScaleKey:@.5, kCIInputAspectRatioKey:@1}];
          region = CGRectMake(0, 0, W/2, H/2);
        }
        NSDictionary *row = compareImage(name, im, region, queue, gpu, cpu, srgb, source);
        [rows addObject:row];
        valid &= [row[@"passed"] boolValue];
      }
    }
    CGColorSpaceRelease(srgb);
    CGColorSpaceRelease(p3);
    CGColorSpaceRelease(working);
    emit(@{@"cases": rows, @"status": valid ? @"observed" : @"failed",
           @"device": queue.device.name, @"reference": @"Core Image software RGBAh"});
    return valid ? 0 : 1;
  }
}
