// Checks the first and repeated compute/transfer companion submissions on the actual ICD.
#define VK_NO_PROTOTYPES
#include "vulkan/vulkan.h"
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define ASSERT(x)                                                                                          \
    do {                                                                                                   \
        if (!(x)) {                                                                                        \
            fprintf(stderr, "line %d failed %s\n", __LINE__, #x);                                          \
            return 2;                                                                                      \
        }                                                                                                  \
    } while (0)
#define VK(call)                                                                                           \
    do {                                                                                                   \
        VkResult r = (call);                                                                               \
        if (r != VK_SUCCESS) {                                                                             \
            fprintf(stderr, "line %d rc=%d %s\n", __LINE__, r, #call);                                     \
            return 1;                                                                                      \
        }                                                                                                  \
    } while (0)
#define I(fn)                                                                                              \
    PFN_##fn fn = (PFN_##fn)get(instance, #fn);                                                            \
    ASSERT(fn)
#define F(fn)                                                                                              \
    PFN_##fn fn = (PFN_##fn)vkGetDeviceProcAddr(d, #fn);                                                   \
    ASSERT(fn)
#define T(t) .sType = VK_STRUCTURE_TYPE_##t
#define WIDTH 64
#define HEIGHT 40
#define WORDS (WIDTH * HEIGHT * 4)
static int mem_type(VkPhysicalDeviceMemoryProperties m, uint32_t mask, VkMemoryPropertyFlags flags) {
    for (int i = 0; i < m.memoryTypeCount; i++)
        if ((mask & (1u << i)) && (m.memoryTypes[i].propertyFlags & flags) == flags)
            return i;
    return -1;
}
int main(int argc, char **argv) {
    ASSERT(argc == 3 || argc == 4);
    const int rounds = 8;
    void *lib = dlopen(argv[1], RTLD_LOCAL | RTLD_NOW);
    if (!lib) {
        fprintf(stderr, "%s\n", dlerror());
        return 2;
    }
    PFN_vkGetInstanceProcAddr get = dlsym(lib, "vk_icdGetInstanceProcAddr");
    ASSERT(get);
    VkInstance instance = NULL;
    I(vkCreateInstance);
    VkApplicationInfo ai = {T(APPLICATION_INFO), .apiVersion = VK_API_VERSION_1_3,
                            .pApplicationName = "MediaCompanionCheck"};
    VkInstanceCreateInfo ici = {T(INSTANCE_CREATE_INFO), .pApplicationInfo = &ai};
    VK(vkCreateInstance(&ici, NULL, &instance));
    I(vkDestroyInstance);
    I(vkEnumeratePhysicalDevices);
    I(vkGetPhysicalDeviceProperties);
    I(vkGetPhysicalDeviceQueueFamilyProperties);
    I(vkGetPhysicalDeviceMemoryProperties);
    I(vkGetPhysicalDeviceImageFormatProperties);
    I(vkCreateDevice);
    I(vkGetDeviceProcAddr);
    uint32_t n = 1;
    VkPhysicalDevice pd;
    VK(vkEnumeratePhysicalDevices(instance, &n, &pd));
    VkPhysicalDeviceProperties prop;
    vkGetPhysicalDeviceProperties(pd, &prop);
    ASSERT(prop.vendorID == 0x8086 && prop.deviceID == 0x7d55);
    VkPhysicalDeviceMemoryProperties mem;
    vkGetPhysicalDeviceMemoryProperties(pd, &mem);
    VkQueueFamilyProperties family[16];
    n = 16;
    vkGetPhysicalDeviceQueueFamilyProperties(pd, &n, family);
    uint32_t compute = UINT32_MAX, copy = UINT32_MAX, media = UINT32_MAX, graphics = UINT32_MAX;
    for (unsigned i = 0; i < n; i++) {
        const uint32_t f = family[i].queueFlags;
        if (f & VK_QUEUE_GRAPHICS_BIT)
            graphics = i;
        else if (f & VK_QUEUE_COMPUTE_BIT)
            compute = i;
        else if (f & VK_QUEUE_VIDEO_DECODE_BIT_KHR)
            media = i;
        else if (f & VK_QUEUE_TRANSFER_BIT)
            copy = i;
    }
    ASSERT(compute < n && copy < n && media < n && graphics < n);
    const float priority = 1;
    uint32_t ids[] = {compute, copy, media, graphics};
    VkDeviceQueueCreateInfo configs[4];
    for (int i = 0; i < 4; i++)
        configs[i] = (VkDeviceQueueCreateInfo){T(DEVICE_QUEUE_CREATE_INFO), .queueFamilyIndex = ids[i],
                                               .queueCount = 1, .pQueuePriorities = &priority};
    VkDeviceCreateInfo info = {T(DEVICE_CREATE_INFO), .queueCreateInfoCount = argc == 4 ? 4u : 3u,
                               .pQueueCreateInfos = configs};
    VkDevice d;
    VK(vkCreateDevice(pd, &info, NULL, &d));
    F(vkDestroyDevice);
    F(vkGetDeviceQueue);
    F(vkDeviceWaitIdle);
    F(vkCreateImage);
    F(vkGetImageMemoryRequirements);
    F(vkBindImageMemory);
    F(vkCreateImageView);
    F(vkAllocateMemory);
    F(vkCreateBuffer);
    F(vkGetBufferMemoryRequirements);
    F(vkBindBufferMemory);
    F(vkMapMemory);
    F(vkCreateCommandPool);
    F(vkAllocateCommandBuffers);
    F(vkBeginCommandBuffer);
    F(vkEndCommandBuffer);
    F(vkCmdPipelineBarrier);
    F(vkCmdClearColorImage);
    F(vkCmdCopyImage);
    F(vkCmdBindPipeline);
    F(vkCmdBindDescriptorSets);
    F(vkCmdDispatch);
    F(vkCreateShaderModule);
    F(vkCreateDescriptorSetLayout);
    F(vkCreatePipelineLayout);
    F(vkCreateDescriptorPool);
    F(vkAllocateDescriptorSets);
    F(vkUpdateDescriptorSets);
    F(vkCreateComputePipelines);
    F(vkCreateSemaphore);
    F(vkCreateFence);
    F(vkQueueSubmit);
    F(vkWaitForFences);
    F(vkDestroySemaphore);
    F(vkResetFences);
    F(vkResetCommandPool);
    F(vkDestroyCommandPool);
    F(vkDestroyFence);
    F(vkDestroyDescriptorPool);
    F(vkDestroyPipeline);
    F(vkDestroyPipelineLayout);
    F(vkDestroyShaderModule);
    F(vkDestroyDescriptorSetLayout);
    F(vkUnmapMemory);
    F(vkDestroyBuffer);
    F(vkFreeMemory);
    F(vkDestroyImageView);
    F(vkDestroyImage);
    VkQueue q[2];
    VkCommandPool pool[2];
    VkCommandBuffer cmd[3];
    VkImage image[2];
    VkDeviceMemory memory[2];
    VkImageSubresourceRange range = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkImageCreateInfo im = {T(IMAGE_CREATE_INFO),
                            .imageType = VK_IMAGE_TYPE_2D,
                            .format = VK_FORMAT_R8G8B8A8_UNORM,
                            .extent = {WIDTH, HEIGHT, 1},
                            .mipLevels = 1,
                            .arrayLayers = 1,
                            .samples = VK_SAMPLE_COUNT_4_BIT,
                            .tiling = VK_IMAGE_TILING_OPTIMAL,
                            .usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                                     VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
                            .sharingMode = VK_SHARING_MODE_CONCURRENT,
                            .queueFamilyIndexCount = 2,
                            .pQueueFamilyIndices = ids,
                            .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED};
    VkImageFormatProperties image_props;
    VK(vkGetPhysicalDeviceImageFormatProperties(pd, im.format, im.imageType, im.tiling, im.usage, 0,
                                                &image_props));
    ASSERT(image_props.sampleCounts & im.samples);
    for (int i = 0; i < 2; i++) {
        vkGetDeviceQueue(d, ids[i], 0, &q[i]);
        ASSERT(q[i]);
        VkCommandPoolCreateInfo cp = {T(COMMAND_POOL_CREATE_INFO), .queueFamilyIndex = ids[i]};
        VK(vkCreateCommandPool(d, &cp, NULL, &pool[i]));
        VK(vkCreateImage(d, &im, NULL, &image[i]));
        VkMemoryRequirements mr;
        vkGetImageMemoryRequirements(d, image[i], &mr);
        int type = mem_type(mem, mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        ASSERT(type >= 0);
        VkMemoryAllocateInfo ma = {T(MEMORY_ALLOCATE_INFO), .allocationSize = mr.size,
                                   .memoryTypeIndex = (uint32_t)type};
        VK(vkAllocateMemory(d, &ma, NULL, &memory[i]));
        VK(vkBindImageMemory(d, image[i], memory[i], 0));
    }
    for (int i = 0; i < 3; i++) {
        VkCommandBufferAllocateInfo cb = {T(COMMAND_BUFFER_ALLOCATE_INFO), .commandPool = pool[i % 2],
                                          .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
                                          .commandBufferCount = 1};
        VK(vkAllocateCommandBuffers(d, &cb, &cmd[i]));
    }
    VkImageView view;
    VkImageViewCreateInfo vi = {T(IMAGE_VIEW_CREATE_INFO), .image = image[1],
                                .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = im.format,
                                .subresourceRange = range};
    VK(vkCreateImageView(d, &vi, NULL, &view));
    VkBuffer buffer;
    VkDeviceMemory storage;
    uint32_t *mapped = NULL;
    VkBufferCreateInfo bi = {T(BUFFER_CREATE_INFO), .size = 4 * WORDS,
                             .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT};
    VK(vkCreateBuffer(d, &bi, NULL, &buffer));
    VkMemoryRequirements mr;
    vkGetBufferMemoryRequirements(d, buffer, &mr);
    int type = mem_type(mem, mr.memoryTypeBits,
                        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    ASSERT(type >= 0);
    VkMemoryAllocateInfo ma = {T(MEMORY_ALLOCATE_INFO), .allocationSize = mr.size,
                               .memoryTypeIndex = (uint32_t)type};
    VK(vkAllocateMemory(d, &ma, NULL, &storage));
    VK(vkBindBufferMemory(d, buffer, storage, 0));
    VK(vkMapMemory(d, storage, 0, mr.size, 0, (void **)&mapped));
    VkDescriptorSetLayoutBinding ds[2] = {
        {0, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL},
        {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL}};
    VkDescriptorSetLayout dsl;
    VkDescriptorSetLayoutCreateInfo dl = {T(DESCRIPTOR_SET_LAYOUT_CREATE_INFO), .bindingCount = 2,
                                          .pBindings = ds};
    VK(vkCreateDescriptorSetLayout(d, &dl, NULL, &dsl));
    VkPipelineLayout layout;
    VkPipelineLayoutCreateInfo li = {T(PIPELINE_LAYOUT_CREATE_INFO), .setLayoutCount = 1,
                                     .pSetLayouts = &dsl};
    VK(vkCreatePipelineLayout(d, &li, NULL, &layout));
    FILE *f = fopen(argv[2], "rb");
    ASSERT(f);
    uint32_t code[4096];
    size_t length = fread(code, 1, sizeof(code), f);
    ASSERT(feof(f) && length > 0 && length % 4 == 0);
    fclose(f);
    VkShaderModule mod;
    VkShaderModuleCreateInfo sh = {T(SHADER_MODULE_CREATE_INFO), .codeSize = length, .pCode = code};
    VK(vkCreateShaderModule(d, &sh, NULL, &mod));
    VkComputePipelineCreateInfo pi = {T(COMPUTE_PIPELINE_CREATE_INFO), .layout = layout,
                                      .stage = {T(PIPELINE_SHADER_STAGE_CREATE_INFO),
                                                .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = mod,
                                                .pName = "main"}};
    VkPipeline pipeline;
    VK(vkCreateComputePipelines(d, VK_NULL_HANDLE, 1, &pi, NULL, &pipeline));
    VkDescriptorPoolSize sizes[2] = {{ds[0].descriptorType, 1}, {ds[1].descriptorType, 1}};
    VkDescriptorPool descriptors;
    VkDescriptorPoolCreateInfo dpi = {T(DESCRIPTOR_POOL_CREATE_INFO), .poolSizeCount = 2,
                                      .pPoolSizes = sizes, .maxSets = 1};
    VK(vkCreateDescriptorPool(d, &dpi, NULL, &descriptors));
    VkDescriptorSet set;
    VkDescriptorSetAllocateInfo alloc = {T(DESCRIPTOR_SET_ALLOCATE_INFO), .descriptorPool = descriptors,
                                         .descriptorSetCount = 1, .pSetLayouts = &dsl};
    VK(vkAllocateDescriptorSets(d, &alloc, &set));
    VkDescriptorImageInfo idesc = {.imageView = view, .imageLayout = VK_IMAGE_LAYOUT_GENERAL};
    VkDescriptorBufferInfo bdesc = {buffer, 0, VK_WHOLE_SIZE};
    VkWriteDescriptorSet updates[] = {
        {T(WRITE_DESCRIPTOR_SET), .dstSet = set, .dstBinding = 0, .descriptorCount = 1,
         .descriptorType = ds[0].descriptorType, .pImageInfo = &idesc},
        {T(WRITE_DESCRIPTOR_SET), .dstSet = set, .dstBinding = 1, .descriptorCount = 1,
         .descriptorType = ds[1].descriptorType, .pBufferInfo = &bdesc}};
    vkUpdateDescriptorSets(d, 2, updates, 0, NULL);
    VkSemaphore sem[2];
    VkSemaphoreCreateInfo si = {T(SEMAPHORE_CREATE_INFO)};
    for (int i = 0; i < 2; i++)
        VK(vkCreateSemaphore(d, &si, NULL, &sem[i]));
    VkFence fence;
    VkFenceCreateInfo fi = {T(FENCE_CREATE_INFO)};
    VK(vkCreateFence(d, &fi, NULL, &fence));
    printf("family compute=%u copy=%u media=%u with_graphics=%d\n", compute, copy, media, argc == 4);
    fflush(stdout);
    // Alternate clear values on the compute queue. Copy the 4x MSAA image on
    // the transfer queue and validate every sample in a compute shader.
    for (int k = 0; k < rounds; k++) {
        if (k) {
            VK(vkResetFences(d, 1, &fence));
            for (int i = 0; i < 2; i++)
                VK(vkResetCommandPool(d, pool[i], 0));
        }
        memset(mapped, 0x51, 4 * WORDS);
        VkClearColorValue c = {.float32 = {k & 1 ? 1 : 0, k & 2 ? 1 : 0, k & 4 ? 1 : 0, 1}};
        uint32_t expected =
            0xff000000u | (k & 1 ? 0xff : 0) | (k & 2 ? 0xff00 : 0) | (k & 4 ? 0xff0000 : 0);
        VkCommandBufferBeginInfo begin = {T(COMMAND_BUFFER_BEGIN_INFO),
                                          .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
        // Both paths require RCS companions on Meteor Lake. Semaphores
        // order the whole chain, including the final read into host memory.
        VK(vkBeginCommandBuffer(cmd[0], &begin));
        VkImageMemoryBarrier bars[2] = {};
        for (int j = 0; j < 2; j++)
            bars[j] = (VkImageMemoryBarrier){T(IMAGE_MEMORY_BARRIER),
                                             .srcAccessMask = 0,
                                             .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                                             .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                                             .newLayout = VK_IMAGE_LAYOUT_GENERAL,
                                             .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                             .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                             .image = image[j],
                                             .subresourceRange = range};
        vkCmdPipelineBarrier(cmd[0], VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
                             0, NULL, 0, NULL, 2, bars);
        vkCmdClearColorImage(cmd[0], image[0], VK_IMAGE_LAYOUT_GENERAL, &c, 1, &range);
        VK(vkEndCommandBuffer(cmd[0]));
        VK(vkBeginCommandBuffer(cmd[1], &begin));
        VkImageCopy region = {.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                              .dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                              .extent = im.extent};
        vkCmdCopyImage(cmd[1], image[0], VK_IMAGE_LAYOUT_GENERAL, image[1], VK_IMAGE_LAYOUT_GENERAL, 1,
                       &region);
        VK(vkEndCommandBuffer(cmd[1]));
        VK(vkBeginCommandBuffer(cmd[2], &begin));
        vkCmdBindPipeline(cmd[2], VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
        vkCmdBindDescriptorSets(cmd[2], VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1, &set, 0, NULL);
        vkCmdDispatch(cmd[2], WIDTH / 8, HEIGHT / 8, 1);
        VkMemoryBarrier host = {T(MEMORY_BARRIER), .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
                                .dstAccessMask = VK_ACCESS_HOST_READ_BIT};
        vkCmdPipelineBarrier(cmd[2], VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1,
                             &host, 0, NULL, 0, NULL);
        VK(vkEndCommandBuffer(cmd[2]));
        for (int j = 0; j < 3; j++) {
            VkPipelineStageFlags stage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
            VkSubmitInfo sub = {T(SUBMIT_INFO),
                                .waitSemaphoreCount = j > 0,
                                .pWaitSemaphores = j > 0 ? &sem[j - 1] : NULL,
                                .pWaitDstStageMask = &stage,
                                .commandBufferCount = 1,
                                .pCommandBuffers = &cmd[j],
                                .signalSemaphoreCount = j < 2,
                                .pSignalSemaphores = j < 2 ? &sem[j] : NULL};
            VK(vkQueueSubmit(q[j % 2], 1, &sub, j == 2 ? fence : VK_NULL_HANDLE));
        }
        VK(vkWaitForFences(d, 1, &fence, VK_TRUE, 5000000000ull));
        for (int j = 0; j < WORDS; j++)
            if (mapped[j] != expected) {
                fprintf(stderr, "batch %d at %d expected 0x%08x got 0x%08x\n", k, j, expected, mapped[j]);
                return 1;
            }
    }
    VK(vkDeviceWaitIdle(d));
    vkDestroyFence(d, fence, NULL);
    for (int i = 0; i < 2; i++) {
        vkDestroyCommandPool(d, pool[i], NULL);
        vkDestroySemaphore(d, sem[i], NULL);
    }
    vkDestroyDescriptorPool(d, descriptors, NULL);
    vkDestroyPipeline(d, pipeline, NULL);
    vkDestroyShaderModule(d, mod, NULL);
    vkDestroyPipelineLayout(d, layout, NULL);
    vkDestroyDescriptorSetLayout(d, dsl, NULL);
    vkUnmapMemory(d, storage);
    vkDestroyBuffer(d, buffer, NULL);
    vkFreeMemory(d, storage, NULL);
    vkDestroyImageView(d, view, NULL);
    for (int i = 0; i < 2; i++) {
        vkDestroyImage(d, image[i], NULL);
        vkFreeMemory(d, memory[i], NULL);
    }
    vkDestroyDevice(d, NULL);
    vkDestroyInstance(instance, NULL);
    printf("PASS %d rounds %d samples\n", rounds, rounds * WORDS);
    return 0;
}
