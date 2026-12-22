// SPDX-License-Identifier: MIT
#pragma once
#include <vulkan/vulkan_core.h>

static inline int nvmtl_unified(VkPhysicalDeviceType type)
{
    return type == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU;
}

/* Values match the host_visible argument of nvmtl_vk_buffer_create. */
enum { NVMTL_UMA_MAPPED = 4 };
static inline int nvmtl_buffer_placement(int integrated, int shared, int managed, int managed_sysmem)
{
    if (integrated && (shared || managed)) return NVMTL_UMA_MAPPED;
    if (shared) return 2;
    return managed && managed_sysmem;
}

static inline int nvmtl_use_vram(int integrated) { return !integrated; }
#include <errno.h>
static inline int nvmtl_surface_capable(uint32_t vendor, int integrated)
{ return !integrated || vendor == 0x8086; }
static inline int nvmtl_surface_level(uint32_t level, int ws) { return level >= (ws ? 2u : 1u); }
static inline int nvmtl_alias_fits(uint64_t capacity, uint64_t offset, uint64_t required)
{ return offset <= capacity && required <= capacity - offset; }
static inline int nvmtl_surface_writer(int unknown, int ws, int explicitWrite)
{ return unknown ? !ws : explicitWrite; }
static inline unsigned nvmtl_surface_create_flags(int error, int writer, int tile)
{ return error == ENOENT && writer ? 1u | (tile ? 1u << 8 : 0) : 0; }
static inline uint64_t nvmtl_tile4_bytes(uint32_t w, uint32_t h, uint32_t cpp, uint32_t *pitch)
{
    if (!w || !h || w > 16384 || h > 16384 || cpp != 4) return 0;
    *pitch = (w * cpp + 127u) & ~127u;
    return ((uint64_t)*pitch * ((h + 31u) & ~31u) + 65535u) & ~65535ull;
}
static inline uint32_t nvmtl_alias_types(uint32_t image, uint32_t buffer, uint64_t required, uint64_t available)
{ return required <= available ? image & buffer : 0; }
static inline int nvmtl_private_cache(int eligible, int sharing) { return !(eligible && sharing); }
static inline int nvmtl_upload_writer(int shared) { return shared != 0; }
static inline int nvmtl_shared_sync(int shared, int anv) { return shared && anv; }
static inline int nvmtl_owns_alias(int parent, int buffer) { return !parent && buffer; }
static inline uint64_t nvmtl_pending_seq(unsigned n, const uint64_t *out) { return n >= 2 ? out[1] : 0; }

static inline uint64_t nvmtl_dedicated(int integrated, uint64_t heap) { return integrated ? 0 : heap; }

static inline uint64_t nvmtl_uma_budget(uint64_t ram, uint64_t heap)
{
    return ram && (!heap || ram / 2 < heap) ? ram / 2 : heap;
}

static inline int nvmtl_needs_sync(VkMemoryPropertyFlags flags)
{
    return (flags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) && !(flags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
}

/* Keep the first compatible type at equal rank. Internal staging buffers and
   imported pointers require coherence. Metal buffers can do cache maintenance. */
enum nvmtl_memory_use { NVMTL_PRIVATE, NVMTL_MAPPED, NVMTL_COHERENT, NVMTL_SYSMEM };
static inline int nvmtl_memory_type(const VkPhysicalDeviceMemoryProperties *p, uint32_t bits,
                                    int integrated, enum nvmtl_memory_use use)
{
    int best = -1, rank = -1;
    for (uint32_t i = 0; i < p->memoryTypeCount; ++i) {
        if (!(bits & (1u << i))) continue;
        VkMemoryPropertyFlags f = p->memoryTypes[i].propertyFlags;
        int local = !!(f & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        int visible = !!(f & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT);
        int coherent = !!(f & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        int cached = !!(f & VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
        int score;
        if (use == NVMTL_PRIVATE) {
            if (!local) continue;
            score = integrated && !visible;
        } else if (!integrated && use == NVMTL_SYSMEM) {
            if (local) continue;
            return (int)i;
        } else {
            if (!visible || ((!integrated || use == NVMTL_COHERENT) && !coherent)) continue;
            score = integrated ? 2 * cached + coherent : !local;
        }
        if (score > rank) { rank = score; best = (int)i; }
    }
    return best;
}
