// SPDX-License-Identifier: MIT
#include "nvmtl_uma.h"
#include <assert.h>
#include <stdio.h>

int main(void)
{
    const int uma = nvmtl_unified(VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU);
    const int discrete = nvmtl_unified(VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU);
    assert(uma && !discrete && !nvmtl_unified(VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU));
    assert(!nvmtl_use_vram(uma) && nvmtl_use_vram(discrete));
    assert(nvmtl_buffer_placement(uma, 1, 0, 0) == NVMTL_UMA_MAPPED);
    assert(nvmtl_buffer_placement(uma, 0, 1, 0) == NVMTL_UMA_MAPPED);
    assert(nvmtl_buffer_placement(uma, 0, 0, 0) == 0);
    assert(nvmtl_buffer_placement(discrete, 1, 0, 0) == 2);
    assert(nvmtl_buffer_placement(discrete, 0, 1, 0) == 0);
    assert(nvmtl_buffer_placement(discrete, 0, 1, 1) == 1);
    const uint64_t gb = 1ull << 30;
    assert(nvmtl_dedicated(uma, 12 * gb) == 0);
    assert(nvmtl_dedicated(discrete, 12 * gb) == 12 * gb);
    assert(nvmtl_uma_budget(16 * gb, 12 * gb) == 8 * gb);
    assert(nvmtl_uma_budget(32 * gb, 12 * gb) == 12 * gb);
    assert(nvmtl_uma_budget(0, 12 * gb) == 12 * gb);
    assert(nvmtl_uma_budget(16 * gb, 0) == 8 * gb);

    const unsigned local = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    const unsigned host = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT;
    const unsigned coherent = VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    const unsigned cached = VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
    VkPhysicalDeviceMemoryProperties p = { .memoryTypeCount = 5 };
    p.memoryTypes[0].propertyFlags = local | host | coherent;
    p.memoryTypes[1].propertyFlags = local | host | cached;
    p.memoryTypes[2].propertyFlags = local | host | coherent | cached;
    p.memoryTypes[3].propertyFlags = local;
    p.memoryTypes[4].propertyFlags = local | host;
    // Shared and single-copy Managed use the same mapped policy.
    const enum nvmtl_memory_use uses[] = { NVMTL_MAPPED, NVMTL_SYSMEM };
    for (unsigned i = 0; i < 2; ++i) {
        assert(nvmtl_memory_type(&p, 31, uma, uses[i]) == 2);
        assert(nvmtl_memory_type(&p, 27, uma, uses[i]) == 1);
        assert(nvmtl_memory_type(&p, 25, uma, uses[i]) == 0);
        assert(nvmtl_memory_type(&p, 16, uma, uses[i]) == 4);
        assert(nvmtl_memory_type(&p, 8, uma, uses[i]) == -1);
    }
    assert(!nvmtl_needs_sync(p.memoryTypes[2].propertyFlags));
    assert(nvmtl_needs_sync(p.memoryTypes[1].propertyFlags));
    assert(nvmtl_needs_sync(p.memoryTypes[4].propertyFlags));
    assert(nvmtl_memory_type(&p, 3, uma, NVMTL_COHERENT) == 0);
    assert(nvmtl_memory_type(&p, 31, uma, NVMTL_PRIVATE) == 3);
    assert(nvmtl_memory_type(&p, 7, uma, NVMTL_PRIVATE) == 0);
    assert(nvmtl_memory_type(&p, 0, uma, NVMTL_PRIVATE) == -1);
    assert(nvmtl_memory_type(&p, 31, discrete, NVMTL_PRIVATE) == 0);
    assert(nvmtl_memory_type(&p, 31, discrete, NVMTL_SYSMEM) == -1);
    p.memoryTypes[3].propertyFlags = host;
    p.memoryTypes[4].propertyFlags = host | coherent;
    assert(nvmtl_memory_type(&p, 31, discrete, NVMTL_SYSMEM) == 3);
    assert(nvmtl_memory_type(&p, 31, discrete, NVMTL_MAPPED) == 4);
    assert(nvmtl_memory_type(&p, 15, discrete, NVMTL_MAPPED) == 0);
    assert(nvmtl_memory_type(&p, 24, discrete, NVMTL_PRIVATE) == -1);
    puts("UMA memory selection, cache policy and budgets passed");
}
