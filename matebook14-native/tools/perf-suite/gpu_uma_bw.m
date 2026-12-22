#import "common.h"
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
      ((float *)a.contents)[i] = 1;
    NSMutableDictionary *out = [@{@"device" : d.name} mutableCopy];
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
            *p = 0;
            IOSurfaceUnlock(s, 0, NULL);
            if (!ok)
              return 1;
          } else if (((float *)b.contents)[n] != (k ? 1 : 2))
            return 1;
        }
      }
      double sec = (CACurrentMediaTime() - start) / reps;
      out[@[ @"vec4_GBs", @"glass9_Gpix_s", @"surface_roundtrip_us" ][k]] =
          @(k == 2 ? sec * 1e6 : n * (k ? 1. : 32.) / sec / 1e9);
      k++;
    }
    emit(out);
    return 0;
  }
}
