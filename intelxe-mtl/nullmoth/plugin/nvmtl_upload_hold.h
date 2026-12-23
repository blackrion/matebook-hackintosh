// SPDX-License-Identifier: MIT
#pragma once
// Move ownership, including the pool allocation and imported VkDeviceMemory.
// Neither the caller's image nor its stack buffer has to survive the wait.
typedef struct { nvk_image image; nvk_buffer buffer; } nvmtl_upload_owner;
static void nvmtl_upload_release(void *ctx)
{
    nvmtl_upload_owner *owner = ctx;
    if (owner->image.img) nvmtl_vk_image_destroy_now(&owner->image);
    if (owner->buffer.buf) nvmtl_vk_buffer_destroy(&owner->buffer);
    free(owner);
}
static void nvmtl_upload_move(uint64_t seq, nvk_image *img, nvk_buffer *buf)
{
    nvmtl_upload_owner *owner = calloc(1, sizeof *owner);
    if (owner) {
        if (img) owner->image = *img;
        if (buf) owner->buffer = *buf;
        nvmtl_hold_until(seq, 0, VK_NULL_HANDLE, nvmtl_upload_release, owner);
    }
    if (img) memset(img, 0, sizeof *img);
    if (buf) memset(buf, 0, sizeof *buf);
}
static void nvmtl_quarantine_image(nvk_image *img, nvk_buffer *buf)
{
    nvmtl_upload_move(img->upload_hold, img, buf);
}
static void nvmtl_upload_rel(nvk_image *img, void (*rel)(void *), void *ctx)
{
    if (!rel) return;
    if (img->upload_hold > atomic_load(&g_sub_wm))
        nvmtl_hold_until(img->upload_hold, 0, VK_NULL_HANDLE, rel, ctx);
    else rel(ctx);
}
