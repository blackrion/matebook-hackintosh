// SPDX-License-Identifier: MIT
// Reuse the actual recovery state machine and its host-only Mesa mock.
#define main legacy_recover_tests
#include "recover_unit.c"
#undef main
#include <assert.h>

static uint64_t tick;
static unsigned calls;
static VkResult result;
static int swap;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t entered = PTHREAD_COND_INITIALIZER;
static int waiting;
static VkResult pvkWaitForFences(VkDevice dev, uint32_t n, const VkFence *f, VkBool32 all, uint64_t ns)
{
    assert(dev == g_dev && n == 1 && f && all && ns <= 100000000 && g_fence_waiters == 1);
    ++calls;
    tick += ns;
    if (swap) {
        pthread_mutex_lock(&lock);
        waiting = 1;
        pthread_cond_signal(&entered);
        pthread_mutex_unlock(&lock);
        while (!atomic_load(&g_recovering)) usleep(50);
    }
    return result;
}
#define FT_POINT(x) ((void)0)
#define clock_gettime_nsec_np(x) tick
#include "../../../nullmoth/plugin/nvmtl_mtl_wait.h"
#undef clock_gettime_nsec_np

static void *replace_queue(void *p)
{
    pthread_mutex_lock(&lock);
    while (!waiting) pthread_cond_wait(&entered, &lock);
    pthread_mutex_unlock(&lock);
    return lose_thread(p);
}
static int finish(unsigned gen)
{
    VkResult r = nvmtl_mtl_wait(VK_NULL_HANDLE, gen, tick, 5000, 0, 1);
    assert(!g_fence_waiters);
    return r == VK_SUCCESS ? 0 : nvmtl_vk_lost(5, gen, 0, "mock wait", r);
}
int main(void)
{
    unsetenv("NVMTL_GPU_RECOVERY");
    unsetenv("NVMTL_RECOVER_MAX");
    g_mtl_wait = 1;
    panv_recover = mock_recover;
    result = VK_TIMEOUT;
    swap = 1;
    for (unsigned gen = 0; gen < 2; ++gen) {
        waiting = 0;
        loser l = {gen, 3, 0};
        pthread_t t;
        assert(!pthread_create(&t, NULL, replace_queue, &l));
        assert(finish(gen) == -4);
        pthread_join(t, NULL);
        assert(l.r == -3 && m_waiters_seen == 0 && g_loss_gen == gen + 1);
        assert(calls == gen + 1 && tick == calls * 100000000ull && !g_done_mask);
        assert(finish(gen) == -4 && calls == gen + 1 && m_calls == (int)gen + 1);
    }
    swap = 0;
    m_lost = m_banned = 0;
    tick = calls = 0;
    assert(finish(2) == -5 && tick == 10000000000ull && calls == 100);
    assert(!g_done_mask && g_state == 1 && m_flags == NVMTL_ANV_RECOVER_QUERY);
    result = VK_ERROR_UNKNOWN;
    assert(finish(2) == -5 && g_state == 1 && !g_done_mask);
    m_lost = m_banned = 1;
    assert(finish(2) == -3 && g_loss_gen == 3 && !g_done_mask);
    assert(finish(2) == -4 && g_state == 1 && !g_done_mask);
    result = VK_SUCCESS;
    assert(finish(3) == 0 && !g_fence_waiters);
    puts("mtl_wait_unit PASS");
}
