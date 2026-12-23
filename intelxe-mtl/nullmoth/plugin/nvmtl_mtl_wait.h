// SPDX-License-Identifier: MIT
#pragma once

// Included after Vulkan dispatch and recovery state. The deadline includes time
// spent outside Vulkan waiting for another thread to finish replacing a queue.
static VkResult nvmtl_mtl_wait(VkFence fence, unsigned gen, uint64_t start,
                               long budget_ms, long spin_us, int window_server)
{
    const uint64_t limit = window_server ? 10000000000ull : (uint64_t)budget_ms * 10000000ull;
    uint64_t check = 5000000000ull;
    uint64_t report = (uint64_t)budget_ms * 1000000ull;
    for (;;) {
        if (gen != atomic_load(&g_loss_gen) || g_state != 1) return VK_ERROR_DEVICE_LOST;
        const uint64_t elapsed = clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW) - start;
        if (elapsed >= limit) return VK_TIMEOUT;
        // Short waits reset per-call stall detection. Check ANV cumulatively.
        if (elapsed >= check) {
            if (nvmtl_mtl_loss_confirmed(gen)) return VK_ERROR_DEVICE_LOST;
            check = elapsed + 5000000000ull;
            continue;
        }
        if (elapsed >= report) {
            nvlog("vk: MTL fence still pending after %llu ms", (unsigned long long)(elapsed / 1000000));
            report = elapsed + (uint64_t)budget_ms * 1000000ull;
        }
        if (!nvmtl_wait_try_enter(&gen)) {
            if (gen != atomic_load(&g_loss_gen)) return VK_ERROR_DEVICE_LOST;
            usleep(200);
            continue;
        }
        uint64_t slice = limit - elapsed;
        if (slice > 100000000ull) slice = 100000000ull;
        if (spin_us > 0 && elapsed / 1000 < (uint64_t)spin_us) slice = 0;
        FT_POINT(FT_WAIT_IN);
        VkResult result = pvkWaitForFences(g_dev, 1, &fence, VK_TRUE, slice);
        nvmtl_wait_leave();
        FT_POINT(FT_WAIT_OUT);
        if (gen != atomic_load(&g_loss_gen)) return VK_ERROR_DEVICE_LOST;
        if (result != VK_TIMEOUT) return result;
        if (!slice) __builtin_ia32_pause();
    }
}
