// SPDX-License-Identifier: MIT
#include <assert.h>
#include <stdio.h>
#include <vulkan/vulkan.h>
#include "../nvmtl_rp_deps.h"
#define INST(n, op) (((n) << 16) | (op))
static void scan(void)
{
    uint32_t w[] = {0x07230203, 0x10000, 0, 10, 0, INST(4,32), 1, 3, 2,
                    INST(4,59), 1, 4, 3, INST(5,65), 1, 5, 4, 6, INST(3,62), 5, 7};
    size_t n = sizeof w / sizeof *w;
    assert(!nvmtl_rp_spv_writes_storage(w, n));
    assert(nvmtl_rp_spv_writes_storage(w, n-1));
    assert(nvmtl_rp_spv_writes_storage(NULL, n));
    unsigned classes[] = {2, 11, 12, 5349, 6, 7};
    for (unsigned i = 0; i < 6; ++i) {
        w[7] = w[12] = classes[i];
        assert(nvmtl_rp_spv_writes_storage(w, n) == (i < 4));
        assert(!nvmtl_rp_spv_writes_storage(w, n-3));
    }
    w[n-2] = 10;
    assert(nvmtl_rp_spv_writes_storage(w, n));
    unsigned ops[] = {99, 228, 234, 318, 6035, 65535};
    for (unsigned i = 0; i < 6; ++i) {
        w[n-3] = INST(3, ops[i]);
        assert(nvmtl_rp_spv_writes_storage(w, n));
    }
    w[5] = 0;
    assert(nvmtl_rp_spv_writes_storage(w, n));
}
int main(void)
{
    scan();
    assert(nvmtl_rp_narrow(0x8086, 1, NULL, 0));
    assert(!nvmtl_rp_narrow(0x8086, 0, NULL, 0));
    assert(!nvmtl_rp_narrow(0x1002, 1, NULL, 0));
    assert(!nvmtl_rp_narrow(0x8086, 1, "0", 0));
    assert(!nvmtl_rp_narrow(0x8086, 1, "1", 1));
    assert(nvmtl_rp_narrow(0x8086, 0, "1", 0));
    for (int m = 0; m < 32; ++m) {
        int color = m&1, depth = m&2, fetch = color && (m&4), storage = m&8, narrow = m&16;
        VkSubpassDependency a[3]; VkSubpassDependency2 b[3];
        nvmtl_rp_plan(a,narrow,color,depth,fetch,storage);
        nvmtl_rp_plan2(b,narrow,color,depth,fetch,storage);
        for (int i = 0; i < 3; ++i) {
            assert(b[i].sType == VK_STRUCTURE_TYPE_SUBPASS_DEPENDENCY_2 && !b[i].pNext && !b[i].viewOffset);
            assert(a[i].srcSubpass == b[i].srcSubpass && a[i].dstSubpass == b[i].dstSubpass);
            assert(a[i].srcAccessMask == b[i].srcAccessMask && a[i].dstAccessMask == b[i].dstAccessMask);
            assert(a[i].srcStageMask == b[i].srcStageMask && a[i].dstStageMask == b[i].dstStageMask);
            assert(a[i].dependencyFlags == b[i].dependencyFlags);
        }
        assert(a[2].dependencyFlags == VK_DEPENDENCY_BY_REGION_BIT && a[2].srcAccessMask == VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT && a[2].dstAccessMask == VK_ACCESS_INPUT_ATTACHMENT_READ_BIT);
        if (!narrow) {
            assert(a[0].srcAccessMask == VK_ACCESS_MEMORY_WRITE_BIT && (a[1].dstAccessMask & VK_ACCESS_MEMORY_READ_BIT));
            continue;
        }
        VkAccessFlags writes = (color ? VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT : 0) |
            (depth ? VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT : 0) | (storage ? VK_ACCESS_SHADER_WRITE_BIT : 0);
        assert(a[1].srcAccessMask == writes);
        assert(a[0].dstAccessMask == (writes | VK_ACCESS_INDIRECT_COMMAND_READ_BIT | VK_ACCESS_INDEX_READ_BIT |
            VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_UNIFORM_READ_BIT | VK_ACCESS_SHADER_READ_BIT |
            (color ? VK_ACCESS_COLOR_ATTACHMENT_READ_BIT : 0) | (depth ? VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT : 0) |
            (fetch ? VK_ACCESS_INPUT_ATTACHMENT_READ_BIT : 0)));
        assert(a[1].dstAccessMask & VK_ACCESS_TRANSFER_READ_BIT);
        assert(a[1].dstStageMask == VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
        const VkAccessFlags buf_reads = VK_ACCESS_INDIRECT_COMMAND_READ_BIT | VK_ACCESS_INDEX_READ_BIT |
            VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_UNIFORM_READ_BIT;
        if (storage) assert((a[1].dstAccessMask & a[0].dstAccessMask) == a[0].dstAccessMask);
        else assert(!(a[1].dstAccessMask & buf_reads));
        assert(a[0].srcAccessMask == (VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT));
        assert(!((a[0].srcAccessMask | a[1].dstAccessMask) & (VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT)));
    }
    puts("RP dependencies: scanner, policy and 32 RP1/RP2 cases passed");
}
