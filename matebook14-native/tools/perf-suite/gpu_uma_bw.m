#import "common.h"

// Exact binary fractions keep verification independent of floating point
// contraction. The wrapped 9-tap filter must not pass with a straight copy.
static BOOL validBuffer(const float *input, const float *output, int n, BOOL filter) {
  static const unsigned weight[] = {1, 8, 28, 56, 70, 56, 28, 8, 1};
  for (int i = 0; i < n; ++i) {
    for (int lane = 0; lane < 4; ++lane) {
      float expected = input[4*i + lane] * 2;
      if (filter) {
        float sum = 0;
        for (int tap = 0; tap < 9; ++tap) {
          int pixel = (i & ~2047) | ((i + tap + 2044) % 2048);
          sum += input[4*pixel + lane] * weight[tap];
        }
        expected = sum / 256;
      }
      if (output[4*i + lane] != expected) return NO;
    }
  }
  return YES;
}

int main() {
  @autoreleasepool {
    id<MTLDevice> d = MTLCreateSystemDefaultDevice();
    id<MTLCommandQueue> q = [d newCommandQueue];
    NSError *err = nil;
    NSString *src =
        @"#include <metal_stdlib>\nusing namespace metal;\n"
         "kernel void BENCH_BW_VEC4(device const float4*a[[buffer(0)]],device "
         "float4*b[[buffer(1)]],uint "
         "i[[thread_position_in_grid]]){b[i]=a[i]*2.0f;}"
         "kernel void glass(device const float4*a[[buffer(0)]],device "
         "float4*b[[buffer(1)]],uint i[[thread_position_in_grid]]){float4 "
         "v=0;int w[9]={1,8,28,56,70,56,28,8,1};for(int "
         "j=0;j<9;j++)v+=a[(i&~2047u)|((i+j-4)&2047u)]*float(w[j]);b[i]=v/"
         "256.0f;}"
         "kernel void paint(texture2d<float,access::write> "
         "t[[texture(0)]],uint2 "
         "i[[thread_position_in_grid]]){t.write(float4(1,0,0,1),i);}";
    id<MTLLibrary> lib = [d newLibraryWithSource:src options:nil error:&err];
    if (!lib) {
      NSLog(@"%@", err);
      return 2;
    }
    int n = flag(@"--quick") ? 1 << 20 : 1 << 23,
        reps = flag(@"--quick") ? 3 : 16;
    id<MTLBuffer> a = [d newBufferWithLength:n * 16
                                     options:MTLResourceStorageModeShared],
                  b = [d newBufferWithLength:n * 16
                                     options:MTLResourceStorageModeShared];
    id<MTLTexture> t = surfaceTexture(d, 512);
    if (!a || !b || !t)
      return 2;
    for (int i = 0; i < 4 * n; i++)
      ((float *)a.contents)[i] = (float)((13u*i + ((i >> 5) ^ (i >> 14))) & 255);
    NSMutableDictionary *out = [@{@"device" : d.name, @"elements" : @(n), @"repetitions" : @(reps)} mutableCopy];
    int k = 0;
    for (NSString *name in @[ @"BENCH_BW_VEC4", @"glass", @"paint" ]) {
      id<MTLComputePipelineState> ps =
          [d newComputePipelineStateWithFunction:[lib newFunctionWithName:name]
                                           error:&err];
      if (!ps) {
        NSLog(@"%@", err);
        return 2;
      }
      double start = 0;
      for (int r = -1; r < reps; r++) {
        @autoreleasepool {
          if (!r)
            start = CACurrentMediaTime();
          id<MTLCommandBuffer> cb = [q commandBuffer];
          id<MTLComputeCommandEncoder> e = [cb computeCommandEncoder];
          [e setComputePipelineState:ps];
          if (k == 2) {
            [e setTexture:t atIndex:0];
            [e dispatchThreadgroups:MTLSizeMake(32, 32, 1)
                threadsPerThreadgroup:MTLSizeMake(16, 16, 1)];
          } else {
            [e setBuffer:a offset:0 atIndex:0];
            [e setBuffer:b offset:0 atIndex:1];
            [e dispatchThreadgroups:MTLSizeMake(n / 128, 1, 1)
                threadsPerThreadgroup:MTLSizeMake(128, 1, 1)];
          }
          [e endEncoding];
          if (!complete(cb))
            return 1;
          if (k == 2) {
            IOSurfaceRef s = t.iosurface;
            if (IOSurfaceLock(s, 0, NULL))
              return 1;
            uint32_t *p = IOSurfaceGetBaseAddress(s);
            BOOL ok = *p == 0xffff0000;
            if (r + 1 != reps) *p = 0;
            if (IOSurfaceUnlock(s, 0, NULL) || !ok)
              return 1;
          } else {
            // Verify a different write after every dispatch, including repeats.
            float *values = b.contents;
            if (r >= 0 && !(values[r] >= 0)) return 1;
            if (r + 1 != reps) values[r + 1] = -1;
          }
        }
      }
      double sec = (CACurrentMediaTime() - start) / reps;
      if (k < 2) {
        if (!validBuffer(a.contents, b.contents, n, k == 1)) return 1;
      } else {
        IOSurfaceRef s = t.iosurface;
        if (IOSurfaceLock(s, kIOSurfaceLockReadOnly, NULL)) return 1;
        BOOL ok = YES;
        for (size_t y = 0; y < 512; ++y) {
          const uint8_t *base = IOSurfaceGetBaseAddress(s);
          const uint32_t *p = (const uint32_t *)(base + y * IOSurfaceGetBytesPerRow(s));
          for (size_t x = 0; x < 512; ++x)
            if (p[x] != 0xffff0000) ok = NO;
        }
        if (IOSurfaceUnlock(s, kIOSurfaceLockReadOnly, NULL) || !ok) return 1;
      }
      out[@[ @"vec4_GBs", @"glass9_Gpix_s", @"surface_roundtrip_us" ][k]] =
          @(k == 2 ? sec * 1e6 : n * (k ? 1. : 32.) / sec / 1e9);
      k++;
    }
    out[@"verified_values"] = @(2 * n * 4);
    out[@"verified_surface_pixels"] = @(512 * 512);
    emit(out);
    return 0;
  }
}
