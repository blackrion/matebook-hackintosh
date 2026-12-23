// SPDX-License-Identifier: MIT
#define VK_NO_PROTOTYPES 1
#include <vulkan/vulkan.h>
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <time.h>
#define nvlog(...) ((void)0)
static VkDevice g_dev;
static _Atomic int g_state = 1;
#include "../../../nullmoth/plugin/nvmtl_recover.h"
#define NVMTL_SUBRING 65536u
static _Atomic uint64_t g_sub_wm;
static uint64_t g_sub_done[NVMTL_SUBRING];
static VkResult status = VK_TIMEOUT;
static VkFence expected;
static VkResult pvkWaitForFences(VkDevice dev, uint32_t count, const VkFence *f, VkBool32 all, uint64_t timeout)
{
    assert(dev == g_dev && count == 1 && *f == expected && all && !timeout && g_fence_waiters == 1);
    return status;
}
#include "../../../nullmoth/plugin/nvmtl_quarantine.h"
static void nvmtl_sub_done(uint64_t s) { nvmtl_mark_locked(s); }
typedef struct { void *img, *mem; uint64_t upload_hold; } nvk_image;
typedef struct { void *buf, *mem; } nvk_buffer;
static unsigned images, buffers, imports, queries;
static void nvmtl_vk_image_destroy_now(nvk_image *i) { assert(i->mem); ++images; free(i->mem); }
static void nvmtl_vk_buffer_destroy(nvk_buffer *b) { assert(b->mem); ++buffers; free(b->mem); }
static void release_import(void *ctx) { ++imports; free(ctx); }
#include "../../../nullmoth/plugin/nvmtl_upload_hold.h"
static VkResult query(VkDevice dev, uint32_t flags, struct nvmtl_anv_recover_info *i)
{
    assert(dev == g_dev && flags == NVMTL_ANV_RECOVER_QUERY);
    i->queues_banned = 1;
    i->error = (++queries & 1) ? -EIO : EINVAL;
    return VK_SUCCESS;
}
int main(void)
{
    unsetenv("NVMTL_GPU_RECOVERY");
    g_mtl_wait = 1;
    panv_recover = query;
    g_recoveries = 16;
    assert(nvmtl_vk_lost(2, 0, 0, "test", VK_ERROR_UNKNOWN) == -5);
    assert(queries == 2 && g_recoveries == 16 && g_state == 1 && !g_loss_gen && !g_fence_waiters);
    nvmtl_sub_done(1);
    expected = (VkFence)(uintptr_t)123;
    nvmtl_hold_until(2, 0, expected, NULL, NULL);
    nvk_image img = {&img, malloc(16), 2};
    nvk_buffer buf = {&buf, malloc(16)};
    nvmtl_upload_rel(&img, release_import, malloc(16));
    nvmtl_quarantine_image(&img, &buf);
    assert(!img.img && !buf.buf);
    for (uint64_t s = 3; s <= 140000; ++s) nvmtl_sub_done(s);
    g_loss_gen = 2;
    g_mtl_stopped = 2; // wrong epoch
    nvmtl_hold_reap();
    assert(g_sub_wm == 1 && !images && !buffers && !imports);
    status = VK_ERROR_UNKNOWN;
    nvmtl_hold_reap();
    assert(g_sub_wm == 1 && !images && !buffers && !imports);
    g_mtl_stopped |= 1;
    nvmtl_hold_reap();
    assert(g_sub_wm == 140000 && !g_far_done && images == 1 && buffers == 1 && imports == 1);
    nvmtl_hold_until(140001, 2, expected, NULL, NULL);
    nvmtl_sub_done(140002);
    nvk_buffer host = {&host, malloc(16)};
    nvmtl_upload_move(140001, NULL, &host);
    nvmtl_hold_reap();
    assert(g_sub_wm == 140000 && buffers == 1);
    status = VK_SUCCESS;
    nvmtl_hold_reap();
    assert(g_sub_wm == 140002 && buffers == 2 && !g_holds && !g_fence_waiters);
    puts("quarantine_unit PASS");
}
