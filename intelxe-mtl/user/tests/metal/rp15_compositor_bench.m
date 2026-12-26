// SPDX-License-Identifier: MIT
// clang -O2 -fobjc-arc -framework Foundation -framework Metal rp15_compositor_bench.m -o /tmp/rp15_compositor_bench
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include <time.h>
#include <math.h>

static NSString *const shader =
    @"#include <metal_stdlib>\nusing namespace metal;\n"
    "struct V { float4 pos [[position]]; float2 uv; };"
    "vertex V tri(uint i [[vertex_id]]) { float2 q=float2((i<<1)&2,i&2);"
    " return {float4(q*float2(2,-2)+float2(-1,1),0,1),q}; }"
    "constexpr sampler s(coord::normalized,address::clamp_to_edge,filter::linear);"
    "fragment float4 layer(V v [[stage_in]], constant float &phase [[buffer(0)]]) {"
    " return float4(v.uv,fract(phase+v.uv.x*v.uv.y),1); }"
    "fragment float4 blur(V v [[stage_in]], texture2d<float> a [[texture(0)]]) {"
    " float2 d=float2(1.0/960,1.0/620);"
    " return (a.sample(s,v.uv-d)+2*a.sample(s,v.uv)+a.sample(s,v.uv+d))*.25; }"
    "fragment float4 composite(V v [[stage_in]], texture2d<float> a [[texture(0)]],"
    " texture2d<float> b [[texture(1)]], texture2d<float> c [[texture(2)]]) {"
    " return mix(mix(a.sample(s,v.uv),b.sample(s,v.uv),.5),c.sample(s,v.uv),.375); }";

int main(void) {
    @autoreleasepool {
        id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
        id<MTLCommandQueue> queue = [dev newCommandQueue];
        NSError *error = nil;
        id<MTLLibrary> lib = [dev newLibraryWithSource:shader options:nil error:&error];
        if (!queue || !lib) { NSLog(@"Metal setup failed %@", error); return 1; }
        id<MTLRenderPipelineState> pipeline[3];
        NSArray *names = @[@"layer", @"blur", @"composite"];
        for (int i = 0; i < 3; ++i) {
            MTLRenderPipelineDescriptor *p = [MTLRenderPipelineDescriptor new];
            p.vertexFunction = [lib newFunctionWithName:@"tri"];
            p.fragmentFunction = [lib newFunctionWithName:names[i]];
            p.colorAttachments[0].pixelFormat = MTLPixelFormatBGRA8Unorm;
            pipeline[i] = [dev newRenderPipelineStateWithDescriptor:p error:&error];
            if (!pipeline[i]) { NSLog(@"%@ failed %@", names[i], error); return 2; }
        }
        id<MTLTexture> tex[15];
        for (int i = 0; i < 15; ++i) {
            MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                width:i < 12 ? 960 : 2880 height:i < 12 ? 620 : 1860 mipmapped:NO];
            d.storageMode = MTLStorageModePrivate;
            d.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
            tex[i] = [dev newTextureWithDescriptor:d];
            if (!tex[i]) { NSLog(@"texture %d failed", i); return 3; }
        }
        uint64_t start = 0;
        double gpu = 0;
        unsigned timed = 0;
        for (int frame = -8; frame < 240; ++frame) @autoreleasepool {
            if (!frame) start = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
            id<MTLCommandBuffer> cb = [queue commandBuffer];
            for (int i = 0; i < 15; ++i) {
                MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor renderPassDescriptor];
                rp.colorAttachments[0].texture = tex[i];
                rp.colorAttachments[0].loadAction = MTLLoadActionDontCare;
                rp.colorAttachments[0].storeAction = MTLStoreActionStore;
                id<MTLRenderCommandEncoder> e = [cb renderCommandEncoderWithDescriptor:rp];
                if (!e) { NSLog(@"encoder %d failed", i); return 4; }
                int kind = i < 12 ? i % 2 : 2;
                [e setRenderPipelineState:pipeline[kind]];
                if (!kind) {
                    float phase = (frame + i * 17) / 240.f;
                    [e setFragmentBytes:&phase length:sizeof phase atIndex:0];
                } else if (kind == 1) {
                    [e setFragmentTexture:tex[i-1] atIndex:0];
                } else {
                    static const int inputs[3][3] = {{1,3,5},{7,9,12},{11,12,13}};
                    for (int k = 0; k < 3; ++k) [e setFragmentTexture:tex[inputs[i-12][k]] atIndex:k];
                }
                [e drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
                [e endEncoding];
            }
            [cb commit];
            [cb waitUntilCompleted];
            if (cb.status != MTLCommandBufferStatusCompleted) { NSLog(@"frame %d failed %@", frame, cb.error); return 5; }
            double dt = cb.GPUEndTime - cb.GPUStartTime;
            if (frame >= 0 && cb.GPUStartTime > 0 && isfinite(dt) && dt > 0) { gpu += dt; ++timed; }
        }
        double wall = (clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - start) / 1e6;
        NSDictionary *result = @{@"device":dev.name, @"frames":@240, @"warmup":@8, @"passes_per_frame":@15,
            @"rp_bar_env":NSProcessInfo.processInfo.environment[@"NVMTL_RP_BAR"] ?: @"default",
            @"gpu_timed_frames":@(timed), @"gpu_ms":timed == 240 ? @(gpu*1000) : NSNull.null, @"wall_ms":@(wall)};
        NSData *json = [NSJSONSerialization dataWithJSONObject:result options:0 error:&error];
        if (!json) { NSLog(@"JSON failed %@", error); return 6; }
        fwrite(json.bytes, 1, json.length, stdout);
        putchar('\n');
        return 0;
    }
}
