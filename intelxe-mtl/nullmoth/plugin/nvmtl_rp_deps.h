// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static inline int nvmtl_capture_async_ok(unsigned vendor, int integrated, int enabled,
    int kernel, int early, int marked, int direct, int copied_pages,
    unsigned writes, unsigned previous, int resource)
{
    return vendor == 0x8086 && integrated && enabled && kernel && early && marked &&
        (direct || copied_pages) && (writes >= 8 || previous >= 8) && resource;
}

static inline int nvmtl_rp_narrow(unsigned vendor, int integrated, const char *env, int wide)
{
    if (wide || (env && !strcmp(env, "0"))) return 0;
    return (env && !strcmp(env, "1")) || (vendor == 0x8086 && integrated);
}

// Prove stores local only for Output, Private and Function. Track pointer result
// types, including access chains. Unknown origins, Uniform (legacy BufferBlock),
// physical addresses and extension stores conservatively require publication.
static inline int nvmtl_rp_spv_writes_storage(const uint32_t *w, size_t n)
{
    if (!w || (uintptr_t)w % sizeof(*w) || n <= 5 || w[0] != 0x07230203 ||
        w[1] < 0x10000 || w[1] > 0x10600 || w[4] || !w[3] || w[3] > (1u << 22)) return 1;
    const uint32_t bound = w[3];
    enum { LOCAL_TYPE = 1, LOCAL_PTR = 2 };
    unsigned char *ids = calloc(bound, 1);
    if (!ids) return 1;
    int writes = 1;
    for (size_t i = 5; i < n;) {
        const uint32_t *p = w + i;
        unsigned len = *p >> 16, op = *p & 65535;
        if (!len || len > n - i) goto done;
        if (op == 32) { // OpTypePointer
            if (len != 4 || !p[1] || p[1] >= bound || !p[3] || p[3] >= bound) goto done;
            if (p[2] == 3 || p[2] == 6 || p[2] == 7) ids[p[1]] = LOCAL_TYPE;
        } else if (op == 59 || (op >= 65 && op <= 67) || op == 70 || op == 83 ||
                   op == 55 || op == 245 || op == 169) {
            if (len < (op == 55 ? 3u : 4u) || !p[1] || p[1] >= bound || !p[2] || p[2] >= bound) goto done;
            if (op == 59 && p[3] != 3 && p[3] != 6 && p[3] != 7) ids[p[2]] = 0;
            else ids[p[2]] = ids[p[1]] == LOCAL_TYPE ? LOCAL_PTR : 0;
        } else if (op >= 62 && op <= 64) { // Store, CopyMemory, CopyMemorySized
            if (len < (op == 64 ? 4u : 3u) || p[1] >= bound || ids[p[1]] != LOCAL_PTR ||
                !p[2] || p[2] >= bound) goto done;
        } else if (op == 99 || (op >= 227 && op <= 242) || op == 318 || op == 319 ||
                   op > 403) goto done; // ImageWrite, atomics, unclassified extensions (including matrix stores)
        i += len;
    }
    writes = 0;
done:
    free(ids);
    return writes;
}

#ifdef VK_VERSION_1_2
// Publish attachment writes once on exit, directly to subsequent sampling,
// attachment reuse, transfer and compute. Do not depend on a compute or transfer
// operation existing between adjacent render passes.
static inline void nvmtl_rp_plan(VkSubpassDependency d[3], int narrow, int color,
                                 int depth, int fetch, int storage)
{
    const VkPipelineStageFlags all = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    const VkAccessFlags rw = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    d[0] = (VkSubpassDependency){VK_SUBPASS_EXTERNAL, 0, all, all, VK_ACCESS_MEMORY_WRITE_BIT, rw, 0};
    d[1] = (VkSubpassDependency){0, VK_SUBPASS_EXTERNAL, all, all, VK_ACCESS_MEMORY_WRITE_BIT, rw, 0};
    d[2] = (VkSubpassDependency){0, 0, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
        VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
        VK_ACCESS_INPUT_ATTACHMENT_READ_BIT, VK_DEPENDENCY_BY_REGION_BIT};
    if (!narrow) return;
    VkAccessFlags read = VK_ACCESS_INDIRECT_COMMAND_READ_BIT | VK_ACCESS_INDEX_READ_BIT |
        VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_UNIFORM_READ_BIT | VK_ACCESS_SHADER_READ_BIT;
    VkAccessFlags write = storage ? VK_ACCESS_SHADER_WRITE_BIT : 0;
    if (color) {
        read |= VK_ACCESS_COLOR_ATTACHMENT_READ_BIT;
        write |= VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        if (fetch) read |= VK_ACCESS_INPUT_ATTACHMENT_READ_BIT;
    }
    if (depth) {
        read |= VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT;
        write |= VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    }
    const VkPipelineStageFlags graphics = VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT;
    VkAccessFlags exit_dst = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT |
        VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT | write |
        (color ? VK_ACCESS_COLOR_ATTACHMENT_READ_BIT : 0) |
        (fetch ? VK_ACCESS_INPUT_ATTACHMENT_READ_BIT : 0) |
        (depth ? VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT : 0) |
        (storage ? read : 0);
    // Storage images can become attachments of a different shape. Acquire
    // shader and transfer writes here; on exit, only invalidate buffer-input
    // caches (VF/uniform/indirect) when the render pass itself wrote storage.
    d[0] = (VkSubpassDependency){VK_SUBPASS_EXTERNAL, 0, all, graphics,
        VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT, read | write, 0};
    d[1] = (VkSubpassDependency){0, VK_SUBPASS_EXTERNAL, graphics, all, write, exit_dst, 0};
}
static inline void nvmtl_rp_plan2(VkSubpassDependency2 dst[3], int narrow, int color,
                                  int depth, int fetch, int storage)
{
    VkSubpassDependency d[3];
    nvmtl_rp_plan(d, narrow, color, depth, fetch, storage);
    for (int i = 0; i < 3; ++i)
        dst[i] = (VkSubpassDependency2){VK_STRUCTURE_TYPE_SUBPASS_DEPENDENCY_2, NULL,
            d[i].srcSubpass, d[i].dstSubpass, d[i].srcStageMask, d[i].dstStageMask,
            d[i].srcAccessMask, d[i].dstAccessMask, d[i].dependencyFlags, 0};
}
#endif
