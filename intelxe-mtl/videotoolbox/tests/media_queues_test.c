// SPDX-License-Identifier: MIT
// Topology selection only. The VT media gate exercises actual frame delivery
// and last-user destruction independently.
#include "vt_vk_common.h"
#include <assert.h>

static VkPhysicalDeviceProperties device;
static void properties(VkPhysicalDevice pd, VkPhysicalDeviceProperties *out) {
    (void)pd;
    *out = device;
}
static PFN_vkVoidFunction lookup(VkInstance instance, const char *name) {
    (void)instance;
    return !strcmp(name, "vkGetPhysicalDeviceProperties") ? (PFN_vkVoidFunction)properties : NULL;
}

int main(void) {
    VkQueueFamilyProperties2 q[4] = {0};
    const VkQueueFlags encode = VK_QUEUE_VIDEO_ENCODE_BIT_KHR, decode = VK_QUEUE_VIDEO_DECODE_BIT_KHR;
    // Capabilities and counts observed on 7D55. Sparse binding must not
    // prevent selecting the transfer-only family.
    const VkQueueFlags flags[] = {0x0f, 0x0e, 0x60, 0x0c};
    for (unsigned i = 0; i < 4; ++i) {
        q[i].queueFamilyProperties.queueFlags = flags[i];
        q[i].queueFamilyProperties.queueCount = i == 2 ? 2 : 1;
    }
    device.vendorID = 0x8086;
    device.deviceID = 0x7d55;
    assert(vt_vk_split_media_queues(lookup, NULL, NULL, q, 4, encode));
    assert(vt_vk_split_media_queues(lookup, NULL, NULL, q, 4, decode));
    for (unsigned i = 1; i < 4; ++i) {
        unsigned count = q[i].queueFamilyProperties.queueCount;
        q[i].queueFamilyProperties.queueCount = 0;
        assert(!vt_vk_split_media_queues(lookup, NULL, NULL, q, 4, decode));
        q[i].queueFamilyProperties.queueCount = count;
    }
    q[2].queueFamilyProperties.queueFlags = decode;
    assert(!vt_vk_split_media_queues(lookup, NULL, NULL, q, 4, encode));
    assert(vt_vk_split_media_queues(lookup, NULL, NULL, q, 4, decode));
    q[2].queueFamilyProperties.queueFlags = flags[2];
    q[0].queueFamilyProperties.queueFlags |= decode;
    assert(!vt_vk_split_media_queues(lookup, NULL, NULL, q, 4, decode));
    q[0].queueFamilyProperties.queueFlags = flags[0];
    device.deviceID = 0xe20b;
    assert(!vt_vk_split_media_queues(lookup, NULL, NULL, q, 4, encode));
    device.deviceID = 0x7d55;
    device.vendorID = 0;
    assert(!vt_vk_split_media_queues(lookup, NULL, NULL, q, 4, decode));
    return 0;
}
