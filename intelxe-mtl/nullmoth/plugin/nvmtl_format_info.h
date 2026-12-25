/*
 * nvmtl_format_info.h - single source of truth for pixel format / block size /
 * sRGB / depth-stencil aspect queries across NVMTLDevice.m, NVMTLObjects.m,
 * and nvmtl_vk.c.
 */
#ifndef NVMTL_FORMAT_INFO_H
#define NVMTL_FORMAT_INFO_H

#include <stdint.h>

/* Vulkan core enum values used in pure-C helpers (stable Vulkan 1.0 ABI):
 *   R8_UNORM=9, R8_SRGB=15, R8G8_UNORM=16, R8G8_SRGB=22,
 *   R8G8B8A8_UNORM=37, R8G8B8A8_SRGB=43, B8G8R8A8_UNORM=44, B8G8R8A8_SRGB=50,
 *   A8B8G8R8_UNORM_PACK32=51, A8B8G8R8_SRGB_PACK32=57,
 *   D16_UNORM=124, X8_D24_UNORM_PACK32=125, D32_SFLOAT=126, S8_UINT=127,
 *   D16_UNORM_S8_UINT=128, D24_UNORM_S8_UINT=129, D32_SFLOAT_S8_UINT=130,
 *   BC1_RGB_UNORM_BLOCK=131 .. BC7_SRGB_BLOCK=146.
 *   VK_IMAGE_ASPECT_COLOR_BIT=1, DEPTH_BIT=2, STENCIL_BIT=4.
 */

/* Returns 1 for BC1..BC7 block-compressed Vulkan formats (4x4 blocks, 8 or 16 bytes),
 * 0 for uncompressed formats (sets *bw = *bh = 1, *block_bytes = 0). */
static inline int nvmtl_vk_format_block_info(uint32_t vkfmt, uint32_t *bw, uint32_t *bh, uint32_t *block_bytes)
{
    if (vkfmt >= 131u && vkfmt <= 146u) {
        if (bw) *bw = 4u;
        if (bh) *bh = 4u;
        if (block_bytes) *block_bytes = (vkfmt <= 134u || vkfmt == 139u || vkfmt == 140u) ? 8u : 16u;
        return 1;
    }
    if (bw) *bw = 1u;
    if (bh) *bh = 1u;
    if (block_bytes) *block_bytes = 0u;
    return 0;
}

/* Bidirectional UNORM <-> sRGB counterpart for 8-bit colour formats, or 0. */
static inline uint32_t nvmtl_vk_format_srgb_pair(uint32_t vkfmt)
{
    switch (vkfmt) {
    case 9u:  return 15u; /* R8_UNORM <-> R8_SRGB */
    case 15u: return 9u;
    case 16u: return 22u; /* R8G8_UNORM <-> R8G8_SRGB */
    case 22u: return 16u;
    case 37u: return 43u; /* R8G8B8A8_UNORM <-> R8G8B8A8_SRGB */
    case 43u: return 37u;
    case 44u: return 50u; /* B8G8R8A8_UNORM <-> B8G8R8A8_SRGB */
    case 50u: return 44u;
    case 51u: return 57u; /* A8B8G8R8_UNORM_PACK32 <-> A8B8G8R8_SRGB_PACK32 */
    case 57u: return 51u;
    default:  return 0u;
    }
}

/* Linear UNORM twin of an 8-bit sRGB format (for view-only storage images), or 0. */
static inline uint32_t nvmtl_vk_format_srgb_to_unorm(uint32_t vkfmt)
{
    switch (vkfmt) {
    case 15u: return 9u;
    case 22u: return 16u;
    case 43u: return 37u;
    case 50u: return 44u;
    case 57u: return 51u;
    default:  return 0u;
    }
}

static inline int nvmtl_vk_format_is_srgb(uint32_t vkfmt)
{
    return nvmtl_vk_format_srgb_to_unorm(vkfmt) != 0u;
}

static inline int nvmtl_vk_format_is_depth(uint32_t vkfmt)
{
    return vkfmt == 124u || vkfmt == 125u || vkfmt == 126u ||
           vkfmt == 128u || vkfmt == 129u || vkfmt == 130u;
}

/* Returns VkImageAspectFlags for a Vulkan format.
 * combine_depth_stencil=1 yields DEPTH|STENCIL for combined formats (barriers);
 * combine_depth_stencil=0 yields DEPTH for combined formats (single-aspect copies). */
static inline uint32_t nvmtl_vk_format_depth_aspect(uint32_t vkfmt, int combine_depth_stencil)
{
    switch (vkfmt) {
    case 124u: case 125u: case 126u:
        return 2u; /* VK_IMAGE_ASPECT_DEPTH_BIT */
    case 128u: case 129u: case 130u:
        return combine_depth_stencil ? (2u | 4u) : 2u;
    case 127u:
        return 4u; /* VK_IMAGE_ASPECT_STENCIL_BIT */
    default:
        return 1u; /* VK_IMAGE_ASPECT_COLOR_BIT */
    }
}

#if defined(__OBJC__) && defined(VK_VERSION_1_0)
static inline int nvmtl_mtl_depth_format_info(MTLPixelFormat f, uint32_t *vk, uint32_t *aspect)
{
    switch (f) {
    case MTLPixelFormatDepth16Unorm:
        *vk = VK_FORMAT_D16_UNORM; *aspect = VK_IMAGE_ASPECT_DEPTH_BIT; return 0;
    case MTLPixelFormatDepth32Float:
        *vk = VK_FORMAT_D32_SFLOAT; *aspect = VK_IMAGE_ASPECT_DEPTH_BIT; return 0;
    case MTLPixelFormatStencil8:
        *vk = VK_FORMAT_S8_UINT; *aspect = VK_IMAGE_ASPECT_STENCIL_BIT; return 0;
    case MTLPixelFormatDepth24Unorm_Stencil8:
        *vk = VK_FORMAT_D24_UNORM_S8_UINT; *aspect = VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT; return 0;
    case MTLPixelFormatDepth32Float_Stencil8:
        *vk = VK_FORMAT_D32_SFLOAT_S8_UINT; *aspect = VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT; return 0;
    case MTLPixelFormatX32_Stencil8:
        *vk = VK_FORMAT_D32_SFLOAT_S8_UINT; *aspect = VK_IMAGE_ASPECT_STENCIL_BIT; return 0;
    case MTLPixelFormatX24_Stencil8:
        *vk = VK_FORMAT_D24_UNORM_S8_UINT; *aspect = VK_IMAGE_ASPECT_STENCIL_BIT; return 0;
    default:
        return -1;
    }
}

/* Maps a supported colour / BC MTLPixelFormat to (VkFormat, texel/block bytes, swizzle tag).
 * *a8: 0 = direct, 1 = A8Unorm (R8 with alpha swizzle), 2 = private ARGB8 (format 84). */
static inline int nvmtl_mtl_color_format_info(MTLPixelFormat f, uint32_t *vk, uint32_t *bpp, int *a8)
{
    *a8 = 0;
    switch (f) {
    case MTLPixelFormatA8Unorm:            *vk = VK_FORMAT_R8_UNORM;                   *bpp = 1;  *a8 = 1; return 0;
    /* Apple private ARGB8 format (AppleMetalOpenGLRenderer): stored as RGBA8, view swizzle reorders it. */
    case (MTLPixelFormat)84:               *vk = VK_FORMAT_R8G8B8A8_UNORM;             *bpp = 4;  *a8 = 2; return 0;
    case MTLPixelFormatR8Unorm:            *vk = VK_FORMAT_R8_UNORM;                   *bpp = 1;  return 0;
    case MTLPixelFormatR8Unorm_sRGB:       *vk = VK_FORMAT_R8_SRGB;                    *bpp = 1;  return 0;
    case MTLPixelFormatR8Snorm:            *vk = VK_FORMAT_R8_SNORM;                   *bpp = 1;  return 0;
    case MTLPixelFormatR8Uint:             *vk = VK_FORMAT_R8_UINT;                    *bpp = 1;  return 0;
    case MTLPixelFormatR8Sint:             *vk = VK_FORMAT_R8_SINT;                    *bpp = 1;  return 0;
    case MTLPixelFormatR16Unorm:           *vk = VK_FORMAT_R16_UNORM;                  *bpp = 2;  return 0;
    case MTLPixelFormatR16Snorm:           *vk = VK_FORMAT_R16_SNORM;                  *bpp = 2;  return 0;
    case MTLPixelFormatR16Uint:            *vk = VK_FORMAT_R16_UINT;                   *bpp = 2;  return 0;
    case MTLPixelFormatR16Sint:            *vk = VK_FORMAT_R16_SINT;                   *bpp = 2;  return 0;
    case MTLPixelFormatR16Float:           *vk = VK_FORMAT_R16_SFLOAT;                 *bpp = 2;  return 0;
    case MTLPixelFormatRG8Unorm:           *vk = VK_FORMAT_R8G8_UNORM;                 *bpp = 2;  return 0;
    case MTLPixelFormatRG8Unorm_sRGB:      *vk = VK_FORMAT_R8G8_UNORM;                 *bpp = 2;  return 0;
    case MTLPixelFormatRG8Snorm:           *vk = VK_FORMAT_R8G8_SNORM;                 *bpp = 2;  return 0;
    case MTLPixelFormatRG8Uint:            *vk = VK_FORMAT_R8G8_UINT;                  *bpp = 2;  return 0;
    case MTLPixelFormatRG8Sint:            *vk = VK_FORMAT_R8G8_SINT;                  *bpp = 2;  return 0;
    case MTLPixelFormatR32Uint:            *vk = VK_FORMAT_R32_UINT;                   *bpp = 4;  return 0;
    case MTLPixelFormatR32Sint:            *vk = VK_FORMAT_R32_SINT;                   *bpp = 4;  return 0;
    case MTLPixelFormatR32Float:           *vk = VK_FORMAT_R32_SFLOAT;                 *bpp = 4;  return 0;
    case MTLPixelFormatRG16Unorm:          *vk = VK_FORMAT_R16G16_UNORM;               *bpp = 4;  return 0;
    case MTLPixelFormatRG16Snorm:          *vk = VK_FORMAT_R16G16_SNORM;               *bpp = 4;  return 0;
    case MTLPixelFormatRG16Uint:           *vk = VK_FORMAT_R16G16_UINT;                *bpp = 4;  return 0;
    case MTLPixelFormatRG16Sint:           *vk = VK_FORMAT_R16G16_SINT;                *bpp = 4;  return 0;
    case MTLPixelFormatRG16Float:          *vk = VK_FORMAT_R16G16_SFLOAT;              *bpp = 4;  return 0;
    case MTLPixelFormatRGBA8Unorm:         *vk = VK_FORMAT_R8G8B8A8_UNORM;             *bpp = 4;  return 0;
    case MTLPixelFormatRGBA8Unorm_sRGB:    *vk = VK_FORMAT_R8G8B8A8_SRGB;              *bpp = 4;  return 0;
    case MTLPixelFormatRGBA8Snorm:         *vk = VK_FORMAT_R8G8B8A8_SNORM;             *bpp = 4;  return 0;
    case MTLPixelFormatRGBA8Uint:          *vk = VK_FORMAT_R8G8B8A8_UINT;              *bpp = 4;  return 0;
    case MTLPixelFormatRGBA8Sint:          *vk = VK_FORMAT_R8G8B8A8_SINT;              *bpp = 4;  return 0;
    case MTLPixelFormatBGRA8Unorm:         *vk = VK_FORMAT_B8G8R8A8_UNORM;             *bpp = 4;  return 0;
    case MTLPixelFormatBGRA8Unorm_sRGB:    *vk = VK_FORMAT_B8G8R8A8_SRGB;              *bpp = 4;  return 0;
    case MTLPixelFormatRGB10A2Unorm:       *vk = VK_FORMAT_A2B10G10R10_UNORM_PACK32;   *bpp = 4;  return 0;
    case MTLPixelFormatRGB10A2Uint:        *vk = VK_FORMAT_A2B10G10R10_UINT_PACK32;    *bpp = 4;  return 0;
    case MTLPixelFormatBGR10A2Unorm:       *vk = VK_FORMAT_A2R10G10B10_UNORM_PACK32;   *bpp = 4;  return 0;
    case MTLPixelFormatRG11B10Float:       *vk = VK_FORMAT_B10G11R11_UFLOAT_PACK32;    *bpp = 4;  return 0;
    /* Extended-range formats mapped to same-size Vulkan formats for CoreAnimation wide-colour layers. */
    case MTLPixelFormatBGRA10_XR:          *vk = VK_FORMAT_R16G16B16A16_SFLOAT;        *bpp = 8;  return 0;
    case MTLPixelFormatBGRA10_XR_sRGB:     *vk = VK_FORMAT_R16G16B16A16_SFLOAT;        *bpp = 8;  return 0;
    case MTLPixelFormatBGR10_XR:           *vk = VK_FORMAT_A2R10G10B10_UNORM_PACK32;   *bpp = 4;  return 0;
    case MTLPixelFormatBGR10_XR_sRGB:      *vk = VK_FORMAT_A2R10G10B10_UNORM_PACK32;   *bpp = 4;  return 0;
    case MTLPixelFormatRGB9E5Float:        *vk = VK_FORMAT_E5B9G9R9_UFLOAT_PACK32;     *bpp = 4;  return 0;
    case MTLPixelFormatRG32Uint:           *vk = VK_FORMAT_R32G32_UINT;                *bpp = 8;  return 0;
    case MTLPixelFormatRG32Sint:           *vk = VK_FORMAT_R32G32_SINT;                *bpp = 8;  return 0;
    case MTLPixelFormatRG32Float:          *vk = VK_FORMAT_R32G32_SFLOAT;              *bpp = 8;  return 0;
    case MTLPixelFormatRGBA16Unorm:        *vk = VK_FORMAT_R16G16B16A16_UNORM;         *bpp = 8;  return 0;
    case MTLPixelFormatRGBA16Snorm:        *vk = VK_FORMAT_R16G16B16A16_SNORM;         *bpp = 8;  return 0;
    case MTLPixelFormatRGBA16Uint:         *vk = VK_FORMAT_R16G16B16A16_UINT;          *bpp = 8;  return 0;
    case MTLPixelFormatRGBA16Sint:         *vk = VK_FORMAT_R16G16B16A16_SINT;          *bpp = 8;  return 0;
    case MTLPixelFormatRGBA16Float:        *vk = VK_FORMAT_R16G16B16A16_SFLOAT;        *bpp = 8;  return 0;
    case MTLPixelFormatRGBA32Uint:         *vk = VK_FORMAT_R32G32B32A32_UINT;          *bpp = 16; return 0;
    case MTLPixelFormatRGBA32Sint:         *vk = VK_FORMAT_R32G32B32A32_SINT;          *bpp = 16; return 0;
    case MTLPixelFormatRGBA32Float:        *vk = VK_FORMAT_R32G32B32A32_SFLOAT;        *bpp = 16; return 0;
    case MTLPixelFormatBC1_RGBA:           *vk = VK_FORMAT_BC1_RGBA_UNORM_BLOCK;       *bpp = 8;  return 0;
    case MTLPixelFormatBC1_RGBA_sRGB:      *vk = VK_FORMAT_BC1_RGBA_SRGB_BLOCK;        *bpp = 8;  return 0;
    case MTLPixelFormatBC2_RGBA:           *vk = VK_FORMAT_BC2_UNORM_BLOCK;            *bpp = 16; return 0;
    case MTLPixelFormatBC2_RGBA_sRGB:      *vk = VK_FORMAT_BC2_SRGB_BLOCK;             *bpp = 16; return 0;
    case MTLPixelFormatBC3_RGBA:           *vk = VK_FORMAT_BC3_UNORM_BLOCK;            *bpp = 16; return 0;
    case MTLPixelFormatBC3_RGBA_sRGB:      *vk = VK_FORMAT_BC3_SRGB_BLOCK;             *bpp = 16; return 0;
    case MTLPixelFormatBC4_RUnorm:         *vk = VK_FORMAT_BC4_UNORM_BLOCK;            *bpp = 8;  return 0;
    case MTLPixelFormatBC4_RSnorm:         *vk = VK_FORMAT_BC4_SNORM_BLOCK;            *bpp = 8;  return 0;
    case MTLPixelFormatBC5_RGUnorm:        *vk = VK_FORMAT_BC5_UNORM_BLOCK;            *bpp = 16; return 0;
    case MTLPixelFormatBC5_RGSnorm:        *vk = VK_FORMAT_BC5_SNORM_BLOCK;            *bpp = 16; return 0;
    case MTLPixelFormatBC6H_RGBUfloat:     *vk = VK_FORMAT_BC6H_UFLOAT_BLOCK;          *bpp = 16; return 0;
    case MTLPixelFormatBC6H_RGBFloat:      *vk = VK_FORMAT_BC6H_SFLOAT_BLOCK;          *bpp = 16; return 0;
    case MTLPixelFormatBC7_RGBAUnorm:      *vk = VK_FORMAT_BC7_UNORM_BLOCK;            *bpp = 16; return 0;
    case MTLPixelFormatBC7_RGBAUnorm_sRGB: *vk = VK_FORMAT_BC7_SRGB_BLOCK;             *bpp = 16; return 0;
    case MTLPixelFormatInvalid:            *vk = VK_FORMAT_R8G8B8A8_UNORM;             *bpp = 4;  return 0;
    default: return -1;
    }
}
#endif

#endif
