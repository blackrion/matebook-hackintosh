// Host test for Vulkan startup retry and post-loss WindowServer survival (inert objects).
// Auto-discovered by host_tests.py under intelxe-mtl/nullmoth/plugin/tests/.
#define NVMTL_VK_INIT_TEST_HOOK 1
#import <NVMTLDevice.m>
#include <stdio.h>
#include <stdlib.h>

#define CHECK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "CHECK failed at %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        exit(1); \
    } \
} while (0)

static int g_hook_calls;
static int g_hook_succeed_on;
static int g_saw_lost_during_init;

static int test_vk_init_hook(void) {
    g_hook_calls++;
    /* While initializing (g_state == 2), nvmtl_vk_backend_lost() must NEVER report lost. */
    if (nvmtl_vk_backend_lost()) g_saw_lost_during_init = 1;
    return (g_hook_succeed_on > 0 && g_hook_calls >= g_hook_succeed_on) ? 0 : -1;
}

static void reset_vk_state(void) {
    atomic_store(&g_state, 0);
    atomic_store(&g_ever_up, 0);
    atomic_store(&g_lost_after_up, 0);
    g_hook_calls = 0;
    g_hook_succeed_on = 0;
    g_saw_lost_during_init = 0;
}

static IOSurfaceRef make_test_surface(uint32_t w, uint32_t h) {
    NSDictionary *props = @{
        (id)kIOSurfaceWidth: @(w),
        (id)kIOSurfaceHeight: @(h),
        (id)kIOSurfaceBytesPerElement: @(4),
        (id)kIOSurfaceBytesPerRow: @(w * 4),
        (id)kIOSurfacePixelFormat: @((uint32_t)'BGRA'),
    };
    IOSurfaceRef s = IOSurfaceCreate((__bridge CFDictionaryRef)props);
    CHECK(s != NULL);
    return s;
}

int main(void) {
    @autoreleasepool {
        g_vk_init_test_hook = test_vk_init_hook;

        /* 1. Transient startup failure: fails twice, succeeds on 3rd attempt. */
        reset_vk_state();
        g_hook_succeed_on = 3;
        CHECK(nvmtl_vk_init() == 0);
        CHECK(g_hook_calls == 3);
        CHECK(!g_saw_lost_during_init);
        CHECK(!nvmtl_vk_backend_lost());
        CHECK(!nvmtl_vk_lost_after_up());
        /* Fast path after up does not re-enter hook. */
        CHECK(nvmtl_vk_init() == 0);
        CHECK(g_hook_calls == 3);

        /* Allocate a bare NVMTLDevice instance (bypasses IOKit accelerator port). */
        NVMTLDevice *dev = [NVMTLDevice alloc];
        CHECK(dev != nil);

        /* 2. Terminal startup failure (never came up): must still return nil everywhere. */
        reset_vk_state();
        g_hook_succeed_on = 0;
        CHECK(nvmtl_vk_init() == -1);
        CHECK(g_hook_calls == 3);
        CHECK(!g_saw_lost_during_init);
        CHECK(nvmtl_vk_backend_lost());
        CHECK(!nvmtl_vk_lost_after_up());

        IOSurfaceRef surf = make_test_surface(128, 64);
        MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                                                                      width:128 height:64 mipmapped:NO];
        td.usage = MTLTextureUsageShaderRead | MTLTextureUsageRenderTarget;

        CHECK([dev newTextureWithDescriptor:td] == nil);
        CHECK([dev newTextureWithDescriptor:td iosurface:surf plane:0] == nil);
        NSError *err = nil;
        MTLRenderPipelineDescriptor *rpd = [MTLRenderPipelineDescriptor new];
        rpd.colorAttachments[0].pixelFormat = MTLPixelFormatBGRA8Unorm;
        CHECK([dev newRenderPipelineStateWithDescriptor:rpd error:&err] == nil);
        CHECK(err != nil);
        NVMTLFunction *dummyFn = [NVMTLFunction new];
        dummyFn->_fname = @"dummy_kernel";
        dummyFn->_stage = @"kernel";
        err = nil;
        CHECK([dev newComputePipelineStateWithFunction:(id<MTLFunction>)dummyFn error:&err] == nil);
        CHECK(err != nil);
        CHECK([dev newBufferWithLength:256 options:MTLResourceStorageModeShared] == nil);
        CHECK([dev newSamplerStateWithDescriptor:[MTLSamplerDescriptor new]] == nil);
        CHECK([dev newCommandQueue] == nil);

        /* 3. Device was UP, then lost (simulating GPU RECOVERY REFUSED in WindowServer).
         * Notice g_lost_after_up is still 0 here to verify the zero-race g_ever_up + g_state==-1 path. */
        reset_vk_state();
        g_hook_succeed_on = 1;
        CHECK(nvmtl_vk_init() == 0);
        CHECK(!nvmtl_vk_lost_after_up());
        atomic_store_explicit(&g_state, -1, memory_order_release);
        CHECK(nvmtl_vk_init() == -1);
        CHECK(nvmtl_vk_backend_lost());
        CHECK(nvmtl_vk_lost_after_up());

        /* 3a. IOSurface texture (CoreDisplay::DisplaySurface::GetMTLTexture path). */
        id<MTLTexture> surfTex = [dev newTextureWithDescriptor:td iosurface:surf plane:0];
        CHECK(surfTex != nil);
        CHECK(surfTex.width == 128 && surfTex.height == 64);
        CHECK(surfTex.pixelFormat == MTLPixelFormatBGRA8Unorm);
        CHECK(surfTex.iosurface == surf && surfTex.iosurfacePlane == 0);

        /* View creation and CPU read/write on inert texture must not crash. */
        id<MTLTexture> view = [surfTex newTextureViewWithPixelFormat:MTLPixelFormatBGRA8Unorm_sRGB];
        CHECK(view != nil);
        CHECK(view.pixelFormat == MTLPixelFormatBGRA8Unorm_sRGB);
        uint8_t px[16] = { 1, 2, 3, 4 };
        [surfTex replaceRegion:MTLRegionMake2D(0, 0, 2, 2) mipmapLevel:0 withBytes:px bytesPerRow:8];
        [surfTex getBytes:px bytesPerRow:8 fromRegion:MTLRegionMake2D(0, 0, 2, 2) mipmapLevel:0];

        /* Invalid descriptor still returns nil even after loss. */
        MTLTextureDescriptor *badTd = [MTLTextureDescriptor new];
        badTd.width = 0; badTd.height = 0;
        CHECK([dev newTextureWithDescriptor:badTd] == nil);

        /* 3b. Plain texture. */
        id<MTLTexture> plainTex = [dev newTextureWithDescriptor:td];
        CHECK(plainTex != nil && plainTex.width == 128 && plainTex.height == 64);

        /* 3c. Render pipeline (CA::OGL::MetalContext::create_pipeline_state path). */
        err = nil;
        id<MTLRenderPipelineState> rps = [dev newRenderPipelineStateWithDescriptor:rpd error:&err];
        CHECK(rps != nil && err == nil);

        /* 3d. Compute pipeline. */
        err = nil;
        id<MTLComputePipelineState> cps = [dev newComputePipelineStateWithFunction:(id<MTLFunction>)dummyFn error:&err];
        CHECK(cps != nil && err == nil);

        /* 3e. Shared & Private buffers. */
        id<MTLBuffer> sbuf = [dev newBufferWithLength:1024 options:MTLResourceStorageModeShared];
        CHECK(sbuf != nil && sbuf.length == 1024);
        uint8_t *ptr = (uint8_t *)[sbuf contents];
        CHECK(ptr != NULL);
        ptr[0] = 0x5A; ptr[1023] = 0xA5;
        id<MTLBuffer> pbuf = [dev newBufferWithLength:512 options:MTLResourceStorageModePrivate];
        CHECK(pbuf != nil && pbuf.length == 512);

        /* 3f. Sampler state & Command queue. */
        id<MTLSamplerState> samp = [dev newSamplerStateWithDescriptor:[MTLSamplerDescriptor new]];
        CHECK(samp != nil);
        id<MTLCommandQueue> q = [dev newCommandQueue];
        CHECK(q != nil);

        /* 3g. End-to-end dead command buffer + render encoder using inert texture & pipeline. */
        id<MTLCommandBuffer> cb = [q commandBuffer];
        CHECK(cb != nil);
        MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
        pass.colorAttachments[0].texture = surfTex;
        pass.colorAttachments[0].loadAction = MTLLoadActionClear;
        pass.colorAttachments[0].storeAction = MTLStoreActionStore;
        id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:pass];
        CHECK(enc != nil);
        [enc setRenderPipelineState:rps];
        [enc setFragmentTexture:plainTex atIndex:0];
        [enc setFragmentSamplerState:samp atIndex:0];
        [enc setVertexBuffer:sbuf offset:0 atIndex:0];
        [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
        [enc endEncoding];
        [cb commit];
        [cb waitUntilCompleted];
        CHECK(cb.status == MTLCommandBufferStatusError);

        /* Release all inert objects inside autoreleasepool so ASAN verifies zero leaks/UAF. */
        enc = nil; cb = nil; q = nil; samp = nil; pbuf = nil; sbuf = nil;
        cps = nil; rps = nil; plainTex = nil; view = nil; surfTex = nil;
        CFRelease(surf);
        /* Avoid -[MTLIOAccelDevice dealloc] on the uninitialized bare test allocation. */
        objc_removeAssociatedObjects(dev);
        object_setClass(dev, [NSObject class]);
        dev = nil;
    }

    puts("vk_loss_survival_test: PASS");
    return 0;
}
